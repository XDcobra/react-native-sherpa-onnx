// The encoder priming an audio stream's container declares, and that every
// decode path drops it: the shared rule (ResolveAudioPriming) and the fixtures
// through the SDK's demuxer, decoder, offline extract and live tap.
//
// FFmpeg 8 (the SDK's build) reports the priming of an MP4 edit list only by
// moving the first packets before the stream's start; FFmpeg 9 also reports it
// as initial_padding. Run against both, the fixture tests expect the same.

#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/AudioPacketReader.h"
#include "audio/AudioPriming.h"
#include "audio/FfmpegAudioDecoder.h"
#include "audio/LiveAudioTap.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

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

AudioPrimingSignals Signals(int64_t initialPadding, int64_t firstTs,
                            int64_t startTime, Rational tb, int rate = 48000) {
  AudioPrimingSignals s;
  s.sampleRate = rate;
  s.initialPadding = initialPadding;
  s.timeBase = tb;
  s.firstTs = firstTs;
  s.startTime = startTime;
  return s;
}

constexpr Rational kTb48k{1, 48000};
constexpr Rational kTbUs{1, 1000000};

}  // namespace

TEST(AudioPrimingRule, InitialPaddingIsTakenAsItIs) {
  // Opus in Matroska: pre-skip 312, first packet at -7 ms (whole milliseconds,
  // 336 samples): the declared 312, not the rounded pts.
  const auto p = ResolveAudioPriming(Signals(312, -7000, 0, kTbUs));
  EXPECT_EQ(p.samples, 312);
  EXPECT_EQ(p.source, AudioPrimingSource::InitialPadding);
}

TEST(AudioPrimingRule, AnEditListMovesThePrimingBeforeTheStart) {
  // What FFmpeg 8 exposes for an MP4 edit list: no initial_padding, the first
  // packet before the stream's start by the priming (FFmpeg AAC 1024, Apple AAC
  // 2112, LAME MP3 1105).
  for (int64_t priming : {1024, 2112, 1105}) {
    const auto p = ResolveAudioPriming(Signals(0, -priming, 0, kTb48k));
    EXPECT_EQ(p.samples, priming);
    EXPECT_EQ(p.source, AudioPrimingSource::EditList);
  }
  // No start_time (a container without an edit list): the start is 0.
  EXPECT_EQ(ResolveAudioPriming(Signals(0, -1024, INT64_MIN, kTb48k)).samples, 1024);
  // Another time base than the rate: rescaled, rounded.
  EXPECT_EQ(ResolveAudioPriming(Signals(0, -21, INT64_MIN, {1, 1000})).samples, 1008);
}

TEST(AudioPrimingRule, AnEmptyEditIsLateAudioNotPriming) {
  // Late audio, priming not marked: the first packet is at the start.
  EXPECT_EQ(ResolveAudioPriming(Signals(0, 22976, 22976, kTb48k)).samples, 0);
  // Late audio with the priming marked: 0.5 s of empty edit, media from 1024.
  const auto p = ResolveAudioPriming(Signals(0, 22976, 24000, kTb48k));
  EXPECT_EQ(p.samples, 1024);
  EXPECT_EQ(p.source, AudioPrimingSource::EditList);
}

TEST(AudioPrimingRule, NothingDeclaredIsNoPriming) {
  // AAC as a phone records it: first packet at 0, no tag. Nothing is guessed.
  const auto p = ResolveAudioPriming(Signals(0, 0, INT64_MIN, kTb48k));
  EXPECT_EQ(p.samples, 0);
  EXPECT_EQ(p.source, AudioPrimingSource::None);
  EXPECT_EQ(ResolveAudioPriming(Signals(0, INT64_MIN, INT64_MIN, kTb48k)).samples, 0);
}

TEST(AudioPrimingRule, TheITunSmpbTagWhenNothingElseSaysIt) {
  auto s = Signals(0, 0, INT64_MIN, kTb48k);
  s.iTunSmpb = " 00000000 00000840 000001C0 0000000000046E00 00000000 00000000";
  const auto p = ResolveAudioPriming(s);
  EXPECT_EQ(p.samples, 2112);
  EXPECT_EQ(p.source, AudioPrimingSource::ITunSmpb);
  // One answer, not a sum: the edit list comes first.
  s.firstTs = -2112;
  EXPECT_EQ(ResolveAudioPriming(s).samples, 2112);
  EXPECT_EQ(ResolveAudioPriming(s).source, AudioPrimingSource::EditList);
  // Out of range or not a tag: nothing.
  EXPECT_EQ(ITunSmpbPrimingSamples(" 00000000 00004000 00000000 0000000000046E00"), 0);
  EXPECT_EQ(ITunSmpbPrimingSamples("garbage"), 0);
  EXPECT_EQ(ITunSmpbPrimingSamples(""), 0);
}

namespace {

struct Case {
  const char* fixture;
  int64_t priming;       // samples the container declares
  int64_t audioStartUs;  // media time of the first real sample
};

// av_clicks_aac: FFmpeg's AAC encoder, edit list from 1024. av_clicks_aac_at:
// Apple's encoder, edit list from 2112. av_clicks_aac_frag: fragmented, edit
// list from 1024 (FFmpeg's simple edit-list path). av_audio_late_elst: 0.5 s empty edit,
// then media from 1024. av_clicks_aac_smpb: no edit list, iTunSMPB 1024 (the
// first real sample is a priming length after the first packet, as FFmpeg
// places it). av_clicks_aac_noedit / av_audio_late: nothing declared.
const Case kCases[] = {
    {"av_clicks_aac.mp4", 1024, 0},
    {"av_clicks_aac_at.mp4", 2112, 0},
    {"av_clicks_aac_frag.mp4", 1024, 0},
    {"av_audio_late_elst.mp4", 1024, 500000},
    {"av_clicks_aac_smpb.mp4", 1024, 21333},
    {"av_clicks_aac_noedit.mp4", 0, 0},
    {"av_audio_late.mp4", 0, 478667},
    {"av_clicks_mp3.mp4", 1105, 0},
    {"av_clicks_opus.mkv", 312, 0},
};

std::string TmpF32() { return std::string("/tmp/vid_prime_") + UuidV4() + ".f32"; }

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

/** Index of the first sample of the first click (|x| >= 0.3), or -1. */
int64_t FirstLoud(const std::vector<float>& pcm) {
  for (size_t i = 0; i < pcm.size(); ++i) {
    if (std::fabs(pcm[i]) >= 0.3f) return static_cast<int64_t>(i);
  }
  return -1;
}

/** Frames a decode of the whole stream from its first packet delivers. */
int64_t DecodeAllFrames(const std::shared_ptr<OfflineVideoEntry>& e, int64_t* firstPtsUs) {
  AudioPacketReader reader(e);
  reader.SetNextIndex(0);
  FfmpegAudioDecoder dec;
  EXPECT_TRUE(dec.Configure(*e->audioTrack(), 1).ok);
  int64_t frames = 0;
  *firstPtsUs = INT64_MIN;
  auto drain = [&] {
    PcmChunk c;
    while (dec.Receive(&c)) {
      if (*firstPtsUs == INT64_MIN) *firstPtsUs = c.ptsUs;
      frames += c.frames;
      dec.ReturnChunk(&c);
    }
  };
  while (true) {
    auto pkt = reader.Next(0);
    if (!pkt.ok()) break;
    EXPECT_TRUE(dec.Submit(pkt.value).ok);
    drain();
  }
  EncodedPacket eos;
  dec.Submit(eos);
  drain();
  return frames;
}

int64_t PacketCount(const std::shared_ptr<OfflineVideoEntry>& e) {
  return e->audioTimeline()->size();
}

/** Samples per packet, from the mean packet spacing (FFmpeg 8 reports no frame
 *  size for AAC in MP4; Matroska pts are whole milliseconds). */
int64_t SamplesPerPacket(const std::shared_ptr<OfflineVideoEntry>& e) {
  const AudioTimeline* tl = e->audioTimeline();
  const int64_t n = tl->size();
  AudioPacketEntry a;
  AudioPacketEntry b;
  if (n < 2 || !tl->Get(0, &a).ok || !tl->Get(n - 1, &b).ok) return 0;
  const double us = static_cast<double>(b.ptsUs - a.ptsUs) / static_cast<double>(n - 1);
  return std::llround(us * e->audioTrack()->sampleRate / 1e6);
}

}  // namespace

TEST(AudioPrimingFixtures, TheDemuxerReportsThePrimingTheContainerDeclares) {
  int checked = 0;
  for (const auto& c : kCases) {
    if (!Exists(Fixture(c.fixture))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(c.fixture), "/tmp");
    ASSERT_TRUE(opened.ok()) << c.fixture << " " << opened.status.errorMessage;
    const AudioTrackInfo* track = opened.value->audioTrack();
    ASSERT_NE(track, nullptr) << c.fixture;
    EXPECT_EQ(track->initialPaddingSamples, c.priming) << c.fixture;
    // The track info's audio start (audio.startUs) is the first real sample.
    const auto info = opened.value->Info();
    EXPECT_NEAR(static_cast<double>(info.audioRange.startUs),
                static_cast<double>(c.audioStartUs), 600.0)
        << c.fixture;
    ++checked;
  }
  EXPECT_EQ(checked, static_cast<int>(sizeof(kCases) / sizeof(kCases[0])));
}

// A decode from the stream's first packet drops the priming: its first sample is
// at the first real sample's media time, and it delivers every packet's samples
// but the priming.
TEST(AudioPrimingFixtures, ADecodeFromTheFirstPacketDropsThePriming) {
  int checked = 0;
  for (const auto& c : kCases) {
    if (!Exists(Fixture(c.fixture))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(c.fixture), "/tmp");
    ASSERT_TRUE(opened.ok()) << c.fixture;
    const int64_t perPacket = SamplesPerPacket(opened.value);
    ASSERT_GT(perPacket, 0) << c.fixture;
    int64_t firstPts = 0;
    const int64_t frames = DecodeAllFrames(opened.value, &firstPts);
    // Matroska pts are whole milliseconds: within half of one.
    EXPECT_NEAR(static_cast<double>(firstPts), static_cast<double>(c.audioStartUs), 600.0)
        << c.fixture;
    EXPECT_EQ(frames, PacketCount(opened.value) * perPacket - c.priming) << c.fixture;
    ++checked;
  }
  EXPECT_EQ(checked, static_cast<int>(sizeof(kCases) / sizeof(kCases[0])));
}

// createOfflineAudioBufferFromVideo: a whole-track extract of a clip whose
// priming the edit list declares starts at media time 0 with the click that
// the clip has at 0, and holds the decoded frames after the priming.
TEST(AudioPrimingFixtures, AWholeTrackExtractStartsAtMediaTimeZero) {
  for (const char* f : {"av_clicks_aac.mp4", "av_clicks_aac_at.mp4"}) {
    if (!Exists(Fixture(f))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(f), "/tmp");
    ASSERT_TRUE(opened.ok()) << f;
    const std::string out = TmpF32();
    AudioExtractOptions opts;
    opts.rangeStartUs = -1000000;  // before everything: from the audio's start
    opts.targetSampleRate = 0;
    AudioExtractResult r;
    ASSERT_TRUE(VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r).ok)
        << f;
    EXPECT_EQ(r.mediaStartUs, 0) << f;
    const auto pcm = ReadF32(out);
    std::remove(out.c_str());
    ASSERT_EQ(static_cast<int64_t>(pcm.size()), r.numSamples) << f;
    const int64_t loud = FirstLoud(pcm);
    ASSERT_GE(loud, 0) << f;
    EXPECT_LT(static_cast<double>(loud) * 1e6 / r.sampleRate, 2500.0)
        << f << " the click at 0 is the first sound";
  }
}

namespace {

int WaitSettled(const std::atomic<int>& samples) {
  const auto t0 = std::chrono::steady_clock::now();
  int last = -1;
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const int now = samples.load();
    if (now > 0 && now == last) break;
    last = now;
  }
  return samples.load();
}

}  // namespace

// The live audio tap on a buffer that holds the whole clip: it starts at media
// time 0 with the click the clip has there, not at the priming before it.
TEST(AudioPrimingFixtures, TheLiveTapOfAFullBufferStartsAtMediaTimeZero) {
  if (!Exists(Fixture("av_clicks_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  // A session buffer spools everything (the ring alone does not keep the
  // audio before its oldest frame, the priming packet before 0).
  VideoRegistry::Instance().SetCacheDir("/tmp");
  LiveVideoOptions opts;
  opts.ringUs = 10000000;
  opts.spool.mode = SpoolRetentionMode::Session;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  ASSERT_TRUE(created.ok());
  auto live = created.value;
  LiveIngestOptions ingest;
  ingest.includeAudio = true;
  ASSERT_TRUE(LiveIngest::Run(Fixture("av_clicks_aac.mp4"), live.get(), ingest).ok);

  std::mutex mu;
  std::vector<float> pcm;
  std::atomic<int> samples{0};
  int64_t mediaStartUs = -1;
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 48000,
                        [&](const float* s, int n, int) {
                          std::lock_guard<std::mutex> lk(mu);
                          pcm.insert(pcm.end(), s, s + n);
                          samples += n;
                        },
                        &mediaStartUs)
                  .ok);
  WaitSettled(samples);
  tap.Stop();
  EXPECT_EQ(mediaStartUs, 0);
  std::lock_guard<std::mutex> lk(mu);
  const int64_t loud = FirstLoud(pcm);
  ASSERT_GE(loud, 0);
  EXPECT_LT(static_cast<double>(loud) * 1e6 / 48000, 2500.0)
      << "the click at 0 is the first sound of the tap";
  // Every packet's samples but the priming (142 packets of 1024, priming 1024).
  EXPECT_EQ(static_cast<int64_t>(pcm.size()), 142 * 1024 - 1024);
  VideoRegistry::Instance().Release(live->id());
}

// The track ends where the container declares (the edit list's duration, else
// the sample table's), which can be inside the last packet: a whole-track
// extract holds exactly the declared samples, and the track info's audio end
// is the declared end. FFmpeg 8 reports no frame size for AAC in MP4, so the
// last packet's length comes from the packets, not from the codec.
TEST(AudioPrimingFixtures, AWholeTrackExtractHoldsTheDeclaredDuration) {
  struct End {
    const char* fixture;
    int64_t samples;  // declared, after the priming
    int64_t endUs;    // media time of the declared end
  };
  // av_clicks_aac / av_clicks_mp3 / av_h264_aac: edit list of 3 s / 3 s / 5 s.
  // av_clicks_aac_at: Apple's edit list says 144384. av_clicks_aac_noedit: the
  // sample table, 145024. av_clicks_aac_smpb: the same table less the
  // priming the tag declares, 144000 (the tag's own sample count).
  const End kEnds[] = {
      {"av_clicks_aac.mp4", 144000, 3000000},
      {"av_clicks_aac_at.mp4", 144384, 3008000},
      {"av_clicks_aac_noedit.mp4", 145024, 3021333},
      {"av_clicks_aac_smpb.mp4", 144000, 3021333},
      {"av_clicks_mp3.mp4", 144000, 3000000},
      {"av_h264_aac.mp4", 240000, 5000000},
  };
  int checked = 0;
  for (const auto& c : kEnds) {
    if (!Exists(Fixture(c.fixture))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(c.fixture), "/tmp");
    ASSERT_TRUE(opened.ok()) << c.fixture;
    EXPECT_NEAR(static_cast<double>(opened.value->Info().audioRange.endUs),
                static_cast<double>(c.endUs), 1.0)
        << c.fixture;
    const std::string out = TmpF32();
    AudioExtractOptions opts;
    opts.rangeStartUs = -1000000;
    opts.targetSampleRate = 0;
    AudioExtractResult r;
    ASSERT_TRUE(VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r).ok)
        << c.fixture;
    std::remove(out.c_str());
    EXPECT_EQ(r.numSamples, c.samples) << c.fixture;
    ++checked;
  }
  EXPECT_EQ(checked, static_cast<int>(sizeof(kEnds) / sizeof(kEnds[0])));
}

// A live buffer of a clip ingested as fast as it reads (the clip at once).
namespace {

std::shared_ptr<LiveVideoEntry> IngestLive(const char* fixture, SpoolRetentionMode mode,
                                           int64_t ringSeconds) {
  LiveVideoOptions opts;
  opts.ringUs = ringSeconds * 1000000;
  opts.spool.mode = mode;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  EXPECT_TRUE(created.ok());
  if (!created.ok()) return nullptr;
  LiveIngestOptions ingest;
  ingest.pacing = IngestPacing::AsFast;
  ingest.includeAudio = true;
  EXPECT_TRUE(LiveIngest::Run(Fixture(fixture), created.value.get(), ingest).ok) << fixture;
  return created.value;
}

struct TapRun {
  int64_t mediaStartUs = INT64_MIN;
  std::vector<float> pcm;
};

TapRun RunTap(const std::shared_ptr<LiveVideoEntry>& live) {
  TapRun run;
  std::mutex mu;
  std::atomic<int> samples{0};
  LiveAudioTap tap;
  EXPECT_TRUE(tap.Start(live, 48000,
                        [&](const float* s, int n, int) {
                          std::lock_guard<std::mutex> lk(mu);
                          run.pcm.insert(run.pcm.end(), s, s + n);
                          samples += n;
                        },
                        &run.mediaStartUs)
                  .ok);
  WaitSettled(samples);
  tap.Stop();
  return run;
}

/** Index of the oldest audio packet the live buffer can still read, or -1. */
int64_t OldestReadableAudio(const std::shared_ptr<LiveVideoEntry>& live, EncodedPacket* out) {
  const int64_t n = live->audioTimeline()->size();
  for (int64_t i = 0; i < n; ++i) {
    if (live->ReadAudioPacket(i, out).ok) return i;
  }
  return -1;
}

}  // namespace

// A live buffer without a spool (retention 'none') keeps its audio in the ring
// only. The ring evicted the audio before the oldest frame, and with it the
// stream's first packet (the AAC priming, before 0): the tap then decoded the
// first real frame without the packet before it. The ring keeps that packet:
// the tap of a ring-only buffer that still holds the whole clip delivers the
// same PCM as the tap of a spooled one, from the click at 0 on.
TEST(AudioPrimingLive, ARingOnlyBufferKeepsThePrimingItsFirstSampleNeeds) {
  if (!Exists(Fixture("av_clicks_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  VideoRegistry::Instance().SetCacheDir("/tmp");
  auto ring = IngestLive("av_clicks_aac.mp4", SpoolRetentionMode::None, 10);
  auto spooled = IngestLive("av_clicks_aac.mp4", SpoolRetentionMode::Session, 10);
  ASSERT_TRUE(ring && spooled);
  ASSERT_FALSE(ring->Info().hasActiveSpool);
  EXPECT_EQ(ring->Info().ringEvictedFrames, 0) << "the ring holds the whole clip";
  EncodedPacket first;
  EXPECT_EQ(OldestReadableAudio(ring, &first), 0) << "the priming packet is kept";

  const TapRun a = RunTap(ring);
  const TapRun b = RunTap(spooled);
  EXPECT_EQ(a.mediaStartUs, 0);
  EXPECT_EQ(b.mediaStartUs, 0);
  ASSERT_EQ(a.pcm.size(), b.pcm.size());
  ASSERT_GE(a.pcm.size(), 2048u);
  double firstDiff = 0, firstEnergyA = 0, firstEnergyB = 0;
  for (size_t i = 0; i < 1024; ++i) {
    firstDiff = std::max(firstDiff, static_cast<double>(std::fabs(a.pcm[i] - b.pcm[i])));
    firstEnergyA += static_cast<double>(a.pcm[i]) * a.pcm[i];
    firstEnergyB += static_cast<double>(b.pcm[i]) * b.pcm[i];
  }
  EXPECT_LT(firstDiff, 1e-6) << "the first frame (the click at 0) as the spooled tap decodes it";
  EXPECT_NEAR(firstEnergyA, firstEnergyB, 1e-6 * firstEnergyB);
  double restDiff = 0;
  for (size_t i = 1024; i < a.pcm.size(); ++i) {
    restDiff = std::max(restDiff, static_cast<double>(std::fabs(a.pcm[i] - b.pcm[i])));
  }
  EXPECT_LT(restDiff, 1e-6);
  VideoRegistry::Instance().Release(ring->id());
  VideoRegistry::Instance().Release(spooled->id());
}

// Further in, the ring keeps the packet that holds its oldest frame's time and
// the one before it (the pre-roll a reader starts from, as AudioPacketReader::
// SeekTo does); the tap of such a buffer starts at that pre-roll packet, which
// is not the stream's start (nothing is dropped as priming there).
TEST(AudioPrimingLive, AnEvictingRingKeepsThePreRollOfItsOldestFrame) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  VideoRegistry::Instance().SetCacheDir("/tmp");
  // Keyframes every second, a ring of 1 s: the ring keeps the last GOPs only.
  auto live = IngestLive("av_h264_aac.mp4", SpoolRetentionMode::None, 1);
  ASSERT_TRUE(live);
  const auto info = live->Info();
  ASSERT_GT(info.ringEvictedFrames, 0);
  const int64_t ringStartUs = info.ringRange.startUs;
  ASSERT_GT(ringStartUs, 0);
  EncodedPacket oldest;
  const int64_t i = OldestReadableAudio(live, &oldest);
  ASSERT_GT(i, 0);
  AudioPacketEntry holder;
  AudioPacketEntry after;
  ASSERT_TRUE(live->audioTimeline()->Get(i + 1, &holder).ok);
  ASSERT_TRUE(live->audioTimeline()->Get(i + 2, &after).ok);
  EXPECT_LT(oldest.ptsUs, ringStartUs);
  EXPECT_LE(holder.ptsUs, ringStartUs) << "the next packet holds the ring's start";
  EXPECT_GT(after.ptsUs, ringStartUs);
  const TapRun t = RunTap(live);
  EXPECT_EQ(t.mediaStartUs, oldest.ptsUs);
  VideoRegistry::Instance().Release(live->id());
}

// A finished live buffer reports its audio as the file it came from does: from
// the first real sample (the priming of the first packet is not sound) to the
// end of its newest packet, which the demuxer cut at the declared end. For a
// clip whose sound and picture end together that is the buffer's one end (its
// liveEdgeUs); a clip whose sound ends early keeps that earlier end. A
// whole-track extract holds the declared samples, like the file's.
TEST(AudioPrimingLive, AFinishedLiveBufferHasTheAudioRangeOfItsFile) {
  struct Case {
    const char* fixture;
    int64_t audioEndUs;
    int64_t liveEdgeUs;
    int64_t samples;  // whole-track extract at the source rate
  };
  const Case kLive[] = {
      {"av_clicks_aac.mp4", 3000000, 3000000, 144000},
      {"av_h264_aac.mp4", 5000000, 5000000, 240000},
      {"av_shortaudio_h264_aac.mp4", 1500000, 4000000, 72000},
  };
  VideoRegistry::Instance().SetCacheDir("/tmp");
  int checked = 0;
  for (const auto& c : kLive) {
    if (!Exists(Fixture(c.fixture))) continue;
    auto live = IngestLive(c.fixture, SpoolRetentionMode::Session, 10);
    ASSERT_TRUE(live);
    ASSERT_TRUE(live->Finish().ok);
    auto opened = OfflineVideoEntry::OpenFile(Fixture(c.fixture), "/tmp");
    ASSERT_TRUE(opened.ok()) << c.fixture;
    const auto li = live->Info();
    const auto fi = opened.value->Info();
    EXPECT_EQ(li.audioRange.startUs, fi.audioRange.startUs) << c.fixture;
    EXPECT_EQ(li.audioRange.startUs, 0) << c.fixture;
    EXPECT_EQ(li.audioRange.endUs, fi.audioRange.endUs) << c.fixture;
    EXPECT_NEAR(static_cast<double>(li.audioRange.endUs), static_cast<double>(c.audioEndUs), 1.0)
        << c.fixture;
    EXPECT_EQ(li.liveEdgeUs, c.liveEdgeUs) << c.fixture;
    for (const bool fromLive : {true, false}) {
      const std::string out = TmpF32();
      AudioExtractOptions opts;
      opts.rangeStartUs = -1000000;
      opts.targetSampleRate = 0;
      AudioExtractResult r;
      const std::shared_ptr<VideoEntry> e =
          fromLive ? std::static_pointer_cast<VideoEntry>(live)
                   : std::static_pointer_cast<VideoEntry>(opened.value);
      ASSERT_TRUE(VideoAudioExtractor::Run(e, opts, out, nullptr, nullptr, &r).ok) << c.fixture;
      std::remove(out.c_str());
      EXPECT_EQ(r.mediaStartUs, 0) << c.fixture << (fromLive ? " live" : " file");
      EXPECT_EQ(r.numSamples, c.samples) << c.fixture << (fromLive ? " live" : " file");
    }
    VideoRegistry::Instance().Release(live->id());
    ++checked;
  }
  EXPECT_EQ(checked, 3);
}
