// The audio a live buffer holds, against the file it was ingested from.
//
// A file ingest appends all the audio the file has, also where the sound goes on
// past the last frame: a clip under about 14 fps (a frame interval above the 50 ms
// the ingest reads audio ahead of a frame), or sound longer than the picture.
//
// A finished buffer that dropped its first audio (a maxSeconds spool, or a ring
// without a spool that moved on) reports and extracts the audio it still holds:
// from its oldest packet, where the live tap starts too, to its end.

#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/LiveAudioTap.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) {
  std::ifstream in(p);
  return in.good();
}

std::string TmpF32() { return std::string("/tmp/vid_held_") + UuidV4() + ".f32"; }

std::vector<float> ReadF32(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  std::vector<float> v;
  if (!in) return v;
  v.resize(static_cast<size_t>(in.tellg()) / sizeof(float));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(v.data()),
          static_cast<std::streamsize>(v.size() * sizeof(float)));
  return v;
}

struct Extracted {
  Status status;
  AudioExtractResult result;
  std::vector<float> pcm;
};

/** VideoAudioExtractor at the source rate; [fromUs, toUs), toUs < 0 = to the end. */
Extracted Extract(const std::shared_ptr<VideoEntry>& e, int64_t fromUs, int64_t toUs = -1) {
  Extracted x;
  const std::string out = TmpF32();
  AudioExtractOptions opts;
  opts.rangeStartUs = fromUs;
  opts.rangeEndUs = toUs;
  opts.targetSampleRate = 0;
  x.status = VideoAudioExtractor::Run(e, opts, out, nullptr, nullptr, &x.result);
  if (x.status.ok) x.pcm = ReadF32(out);
  std::remove(out.c_str());
  return x;
}

int64_t Frames(int64_t us, int rate) {
  return std::llround(static_cast<double>(us) * rate / 1e6);
}

double MaxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
  double d = 0;
  for (size_t i = from; i < std::min(a.size(), b.size()); ++i) {
    d = std::max(d, static_cast<double>(std::fabs(a[i] - b[i])));
  }
  return d;
}

class LiveAudioHeld : public ::testing::Test {
 protected:
  void SetUp() override { VideoRegistry::Instance().SetCacheDir("/tmp"); }
  void TearDown() override {
    for (const auto& id : ids_) VideoRegistry::Instance().Release(id);
  }

  std::shared_ptr<LiveVideoEntry> Ingest(const char* fixture, SpoolRetentionMode mode,
                                         int64_t ringSeconds, double maxSeconds = 0,
                                         IngestPacing pacing = IngestPacing::AsFast) {
    LiveVideoOptions opts;
    opts.ringUs = ringSeconds * 1000000;
    opts.spool.mode = mode;
    opts.spool.maxSeconds = maxSeconds;
    auto created = VideoRegistry::Instance().CreateLive(opts);
    EXPECT_TRUE(created.ok());
    if (!created.ok()) return nullptr;
    ids_.push_back(created.value->id());
    LiveIngestOptions ingest;
    ingest.pacing = pacing;
    ingest.includeAudio = true;
    const Status st = LiveIngest::Run(Fixture(fixture), created.value.get(), ingest);
    EXPECT_TRUE(st.ok) << fixture << " " << st.errorCode << " " << st.errorMessage;
    return created.value;
  }

  std::shared_ptr<OfflineVideoEntry> File(const char* fixture) {
    auto opened = OfflineVideoEntry::OpenFile(Fixture(fixture), "/tmp");
    EXPECT_TRUE(opened.ok()) << fixture;
    return opened.ok() ? opened.value : nullptr;
  }

  std::vector<std::string> ids_;
};

/** Index of the oldest audio packet the live buffer can still read, or -1. */
int64_t OldestReadableAudio(const std::shared_ptr<LiveVideoEntry>& live, EncodedPacket* out) {
  const int64_t n = live->audioTimeline()->size();
  for (int64_t i = 0; i < n; ++i) {
    if (live->ReadAudioPacket(i, out).ok) return i;
  }
  return -1;
}

/** Where the live tap of the (still recording) buffer says its PCM starts. */
int64_t TapStartUs(const std::shared_ptr<LiveVideoEntry>& live) {
  LiveAudioTap tap;
  int64_t startUs = INT64_MIN;
  std::atomic<int> samples{0};
  EXPECT_TRUE(tap.Start(live, 48000, [&](const float*, int n, int) { samples += n; }, &startUs)
                  .ok);
  const auto t0 = std::chrono::steady_clock::now();
  while (samples.load() == 0 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  tap.Stop();
  return startUs;
}

}  // namespace

// The file's audio, all of it, in a finished live buffer: the packets, the range
// and a whole-track extract are the file's. The 10 fps clip ends sound and picture
// together at 3 s; the other clip's sound runs 1 s past its picture and keeps its
// own end (the picture, and so liveEdgeUs, ends at 2 s).
TEST_F(LiveAudioHeld, AFileIngestAppendsAllTheAudioOfTheFile) {
  struct Case {
    const char* fixture;
    int64_t audioEndUs;
    int64_t liveEdgeUs;
    int64_t samples;
  };
  const Case kCases[] = {
      {"av_clicks_aac.mp4", 3000000, 3000000, 144000},
      {"av_clicks_aac_10fps.mp4", 3000000, 3000000, 144000},
      {"av_longaudio_aac.mp4", 3000000, 2000000, 144000},
  };
  for (const auto& c : kCases) {
    if (!Exists(Fixture(c.fixture))) {
      ADD_FAILURE() << "missing fixture " << c.fixture;
      continue;
    }
    auto live = Ingest(c.fixture, SpoolRetentionMode::Session, 10);
    ASSERT_TRUE(live);
    ASSERT_TRUE(live->Finish().ok);
    auto file = File(c.fixture);
    ASSERT_TRUE(file);
    EXPECT_EQ(live->audioTimeline()->size(), file->audioTimeline()->size()) << c.fixture;
    const auto li = live->Info();
    const auto fi = file->Info();
    EXPECT_EQ(li.audioRange.startUs, 0) << c.fixture;
    EXPECT_EQ(li.audioRange.endUs, fi.audioRange.endUs) << c.fixture;
    EXPECT_NEAR(static_cast<double>(li.audioRange.endUs), static_cast<double>(c.audioEndUs), 1.0)
        << c.fixture;
    EXPECT_EQ(li.liveEdgeUs, c.liveEdgeUs) << c.fixture;
    const Extracted fromLive = Extract(live, 0);
    const Extracted fromFile = Extract(file, 0);
    ASSERT_TRUE(fromLive.status.ok) << c.fixture << " " << fromLive.status.errorMessage;
    ASSERT_TRUE(fromFile.status.ok) << c.fixture;
    EXPECT_EQ(fromLive.result.numSamples, c.samples) << c.fixture;
    EXPECT_EQ(fromFile.result.numSamples, c.samples) << c.fixture;
    EXPECT_LT(MaxDiff(fromLive.pcm, fromFile.pcm, 0), 1e-6) << c.fixture;
  }
}

// Realtime pacing: the sound past the picture comes in at its own time, not at once
// after the last frame. The sound ends at 3 s; the picture at 2 s.
TEST_F(LiveAudioHeld, ARealtimeIngestPacesTheSoundPastThePicture) {
  if (!Exists(Fixture("av_longaudio_aac.mp4"))) GTEST_FAIL() << "missing fixture";
  const auto t0 = std::chrono::steady_clock::now();
  auto live = Ingest("av_longaudio_aac.mp4", SpoolRetentionMode::Session, 10, 0,
                     IngestPacing::Realtime);
  const double wallS =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  ASSERT_TRUE(live);
  ASSERT_TRUE(live->Finish().ok);
  EXPECT_NEAR(static_cast<double>(live->Info().audioRange.endUs), 3000000.0, 1.0);
  EXPECT_GT(wallS, 2.7) << "the last audio packet (2.987 s) is due at about 2.94 s";
  EXPECT_LT(wallS, 4.0);
}

// A finished buffer that dropped its first audio: the range, the tap and a whole
// extract start at its oldest packet; the extract runs from there to the end, and
// after that packet (decoded without the one before it) has the file's samples.
// A range inside what it holds is the file's; a range it no longer holds is
// VIDEO_FRAME_EVICTED, as a frame there is.
TEST_F(LiveAudioHeld, AnEvictedBufferExtractsTheAudioItHolds) {
  struct Case {
    const char* name;
    SpoolRetentionMode mode;
    double maxSeconds;
  };
  const Case kCases[] = {
      {"maxSeconds 2", SpoolRetentionMode::MaxSeconds, 2.0},
      {"ring only", SpoolRetentionMode::None, 0},
  };
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_FAIL() << "missing fixture";
  auto file = File("av_h264_aac.mp4");
  ASSERT_TRUE(file);
  const int rate = file->audioTrack()->sampleRate;
  for (const auto& c : kCases) {
    // 5 s, a keyframe each second, 48 kHz.
    auto live = Ingest("av_h264_aac.mp4", c.mode, 1, c.maxSeconds);
    ASSERT_TRUE(live);
    const int64_t tapUs = TapStartUs(live);
    ASSERT_TRUE(live->Finish().ok);
    EncodedPacket oldest;
    const int64_t i = OldestReadableAudio(live, &oldest);
    ASSERT_GT(i, 0) << c.name << ": the start was dropped";
    EXPECT_GT(oldest.ptsUs, 2000000) << c.name;
    EXPECT_EQ(tapUs, oldest.ptsUs) << c.name;

    const auto info = live->Info();
    EXPECT_EQ(info.audioRange.startUs, oldest.ptsUs) << c.name;
    EXPECT_NEAR(static_cast<double>(info.audioRange.endUs), 5000000.0, 1.0) << c.name;

    const Extracted whole = Extract(live, 0);
    ASSERT_TRUE(whole.status.ok) << c.name << " " << whole.status.errorCode << " "
                                 << whole.status.errorMessage;
    EXPECT_EQ(whole.result.mediaStartUs, oldest.ptsUs) << c.name;
    EXPECT_EQ(whole.result.numSamples, Frames(5000000, rate) - Frames(oldest.ptsUs, rate))
        << c.name;
    const Extracted same = Extract(file, oldest.ptsUs);
    ASSERT_TRUE(same.status.ok);
    ASSERT_EQ(same.result.numSamples, whole.result.numSamples) << c.name;
    // The file's decode starts a packet earlier: the decoder state it carries from
    // there keeps the samples a little apart (under 1e-3 here, the tone is 0.125).
    EXPECT_LT(MaxDiff(whole.pcm, same.pcm, 1024), 1e-3)
        << c.name << " after the first packet, the file's samples";

    const Extracted inside = Extract(live, 4200000, 4600000);
    const Extracted insideFile = Extract(file, 4200000, 4600000);
    ASSERT_TRUE(inside.status.ok) << c.name << " " << inside.status.errorMessage;
    EXPECT_EQ(inside.result.mediaStartUs, 4200000) << c.name;
    EXPECT_EQ(inside.result.numSamples, Frames(400000, rate)) << c.name;
    EXPECT_LT(MaxDiff(inside.pcm, insideFile.pcm, 0), 1e-6) << c.name;

    const Extracted gone = Extract(live, 500000, 1500000);
    EXPECT_FALSE(gone.status.ok) << c.name;
    EXPECT_EQ(gone.status.errorCode, kErrFrameEvicted) << c.name;
  }
}

namespace {

/** A recording live buffer holding the audio packets [first, last] of a file (the earlier ones dropped by the byte cap). */
std::shared_ptr<LiveVideoEntry> HoldPackets(const std::shared_ptr<OfflineVideoEntry>& file,
                                            int64_t first, int64_t last, bool unsetStart) {
  std::vector<EncodedPacket> pk;
  int64_t held = 0;
  for (int64_t i = 0; i <= last; ++i) {
    EncodedPacket p;
    if (!file->ReadAudioPacket(i, &p).ok) return nullptr;
    if (i >= first) held += static_cast<int64_t>(p.payload.size());
    pk.push_back(std::move(p));
  }
  LiveVideoOptions opts;
  opts.ringUs = 60000000;
  // The audio ring's byte cap is a quarter of the ring's: the packets from `first` fit, the one before does not.
  const int64_t firstSize = static_cast<int64_t>(pk[static_cast<size_t>(first - 1)].payload.size());
  opts.ringMaxBytes = (held + firstSize / 2) * 4;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  if (!created.ok()) return nullptr;
  auto live = created.value;
  // A producer that feeds packets does not know the stream's start time.
  AudioTrackInfo track = *file->audioTrack();
  if (unsetStart) track.startUs = INT64_MIN;
  if (!live->SetAudioConfig(track).ok) return nullptr;
  for (const auto& p : pk) {
    if (!live->AppendAudioPacket(p).ok) return nullptr;
  }
  return live;
}

}  // namespace

// Apple's AAC encoder primes with 2112 samples = two packets and 64 samples. A
// buffer that dropped packet 0 but holds packet 1 still holds priming: the tap
// starts where the extract does (the first real sample), the PCM starts with it,
// and the priming left in the held packets is not in the PCM.
TEST_F(LiveAudioHeld, AMultiPacketPrimingStaysOutOfATapThatStartsInsideIt) {
  if (!Exists(Fixture("av_clicks_aac_at.mp4"))) GTEST_SKIP() << "missing fixture";
  auto file = File("av_clicks_aac_at.mp4");
  ASSERT_TRUE(file);
  const auto* track = file->audioTrack();
  ASSERT_EQ(track->initialPaddingSamples, 2112);
  for (const bool unsetStart : {false, true})
  for (int64_t firstHeld : {1, 2, 3, 6}) {
    auto live = HoldPackets(file, firstHeld, 12, unsetStart);
    ASSERT_TRUE(live) << firstHeld;
    ids_.push_back(live->id());
    EncodedPacket oldest;
    ASSERT_EQ(OldestReadableAudio(live, &oldest), firstHeld) << "dropped packets";
    LiveAudioTap tap;
    int64_t startUs = INT64_MIN;
    std::vector<float> pcm;
    std::mutex mu;
    ASSERT_TRUE(tap.Start(live, 0,
                          [&](const float* s, int n, int) {
                            std::lock_guard<std::mutex> l(mu);
                            pcm.insert(pcm.end(), s, s + n);
                          },
                          &startUs)
                    .ok);
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
      {
        std::lock_guard<std::mutex> l(mu);
        if (static_cast<int64_t>(pcm.size()) >= 12 * 1024 - 2112) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    tap.Stop();
    ASSERT_TRUE(live->Finish().ok);
    const int64_t heldStartUs = HeldAudioStartUs(*live);
    const Extracted ex = Extract(live, 0);
    ASSERT_TRUE(ex.status.ok) << ex.status.errorMessage;
    EXPECT_EQ(startUs, heldStartUs) << firstHeld;
    EXPECT_EQ(startUs, ex.result.mediaStartUs) << firstHeld;
    ASSERT_EQ(static_cast<int64_t>(pcm.size()), ex.result.numSamples) << firstHeld;
    EXPECT_LT(MaxDiff(pcm, ex.pcm, 0), 1e-6) << firstHeld << ": the same samples as the extract";
  }
}
