#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/AudioPacketReader.h"
#include "audio/FfmpegAudioDecoder.h"
#include "audio/LiveAudioTap.h"
#include "demux/FfmpegDemuxer.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <map>
#include <mutex>
#include <fstream>
#include <thread>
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

std::shared_ptr<OfflineVideoEntry> OpenOrSkip(const char* name) {
  const std::string path = Fixture(name);
  if (!Exists(path)) {
    return nullptr;
  }
  auto r = OfflineVideoEntry::OpenFile(path, "/tmp");
  if (!r.ok()) {
    return nullptr;
  }
  return r.value;
}

int DecodeAll(FfmpegAudioDecoder* dec, AudioPacketReader* reader,
              int64_t* firstPts, int* frames) {
  *frames = 0;
  *firstPts = -1;
  while (true) {
    auto pkt = reader->Next(0);
    if (!pkt.ok()) {
      EncodedPacket eos;
      EXPECT_TRUE(dec->Submit(eos).ok);
      break;
    }
    auto st = dec->Submit(pkt.value);
    if (!st.ok) {
      return 0;
    }
    PcmChunk chunk;
    while (dec->Receive(&chunk)) {
      if (*firstPts < 0) {
        *firstPts = chunk.ptsUs;
      }
      *frames += chunk.frames;
      dec->ReturnChunk(&chunk);
    }
  }
  PcmChunk chunk;
  while (dec->Receive(&chunk)) {
    if (*firstPts < 0) {
      *firstPts = chunk.ptsUs;
    }
    *frames += chunk.frames;
    dec->ReturnChunk(&chunk);
  }
  return 1;
}

}  // namespace

TEST(AudioDecode, AacPrimingSampleZeroAtFirstPts) {
  auto e = OpenOrSkip("av_h264_aac.mp4");
  if (!e) {
    GTEST_SKIP() << "missing av_h264_aac.mp4";
  }
  ASSERT_NE(e->audioTrack(), nullptr);
  AudioPacketReader reader(e);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*e->audioTrack()).ok) << "configure";
  int64_t firstPts = -1;
  int frames = 0;
  ASSERT_EQ(DecodeAll(&dec, &reader, &firstPts, &frames), 1);
  EXPECT_GT(frames, 0);
  EXPECT_GE(firstPts, 0);
  EXPECT_LT(firstPts, 50000);
  EXPECT_EQ(dec.sampleRate(), 48000);
}

TEST(AudioDecode, RampSeekTrim) {
  auto e = OpenOrSkip("av_ramp_aac.mp4");
  if (!e) {
    GTEST_SKIP() << "missing av_ramp_aac.mp4";
  }
  AudioPacketReader reader(e);
  const int64_t target = 200000;
  ASSERT_TRUE(reader.SeekTo(target).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*e->audioTrack()).ok);
  int64_t firstPts = -1;
  int frames = 0;
  ASSERT_EQ(DecodeAll(&dec, &reader, &firstPts, &frames), 1);
  EXPECT_GT(frames, 0);
  EXPECT_GE(firstPts, 0);
  EXPECT_LE(firstPts, target + 30000);
}

TEST(AudioDecode, OpusOpens) {
  auto e = OpenOrSkip("av_h264_opus.mkv");
  if (!e) {
    GTEST_SKIP() << "missing av_h264_opus.mkv";
  }
  ASSERT_NE(e->audioTrack(), nullptr);
  EXPECT_EQ(e->audioTrack()->codec, AudioCodec::Opus);
  AudioPacketReader reader(e);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*e->audioTrack()).ok);
  int64_t firstPts = -1;
  int frames = 0;
  ASSERT_EQ(DecodeAll(&dec, &reader, &firstPts, &frames), 1);
  EXPECT_GT(frames, 8000);
}

TEST(AudioDecode, FlushDoesNotReapplyPriming) {
  auto e = OpenOrSkip("av_h264_aac.mp4");
  if (!e) {
    GTEST_SKIP() << "missing av_h264_aac.mp4";
  }
  AudioPacketReader reader(e);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*e->audioTrack()).ok);
  PcmChunk chunk;
  int primedFrames = 0;
  for (int i = 0; i < 8; ++i) {
    auto pkt = reader.Next(0);
    ASSERT_TRUE(pkt.ok());
    ASSERT_TRUE(dec.Submit(pkt.value).ok);
    while (dec.Receive(&chunk)) {
      primedFrames += chunk.frames;
      dec.ReturnChunk(&chunk);
    }
  }
  EXPECT_GT(primedFrames, 0);
  dec.Flush();
  ASSERT_TRUE(reader.SeekTo(0).ok);
  auto pkt = reader.Next(0);
  ASSERT_TRUE(pkt.ok());
  ASSERT_TRUE(dec.Submit(pkt.value).ok);
  int afterFlush = 0;
  while (dec.Receive(&chunk)) {
    afterFlush += chunk.frames;
    dec.ReturnChunk(&chunk);
  }
  // Priming is not re-applied, so the first packet after flush yields PCM
  // (the same packet at start-of-stream is often entirely encoder delay).
  EXPECT_GT(afterFlush, 0);
}

// ---- the live audio tap reads past audio the live buffer no longer holds ----

TEST(LiveAudioTapEvicted, ATapStartedAfterTheRingDroppedTheFirstAudioStillDelivers) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) {
    GTEST_SKIP() << "missing av_h264_aac.mp4";
  }
  LiveVideoOptions opts;
  opts.ringUs = 1000000;
  opts.spool.mode = SpoolRetentionMode::None;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  ASSERT_TRUE(created.ok());
  auto live = created.value;
  LiveIngestOptions fast;
  fast.includeAudio = true;
  ASSERT_TRUE(LiveIngest::Run(Fixture("av_h264_aac.mp4"), live.get(), fast).ok);
  EncodedPacket probe;
  ASSERT_FALSE(live->ReadAudioPacket(0, &probe).ok) << "audio 0 left the ring";
  std::atomic<int> samples{0};
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 16000, [&](const float*, int n, int) {
                   samples += n;
                 }).ok);
  const auto t0 = std::chrono::steady_clock::now();
  while (samples.load() == 0 &&
         std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  tap.Stop();
  EXPECT_GT(samples.load(), 0) << "the tap moved to the oldest audio it holds";
  VideoRegistry::Instance().Release(live->id());
}

// ---- the tap reports where its PCM starts, and every gap it skips ----

namespace {

// File -> live entry by hand (the interleave LiveIngest uses), so a test can
// stop half way.
struct ManualFeed {
  FfmpegDemuxer demux;
  int64_t video = 0;
  int64_t audio = 0;

  bool Open(const std::string& path, LiveVideoEntry* live) {
    if (!demux.Open(path).ok || !demux.hasAudio()) return false;
    if (!live->SetAudioConfig(*demux.audioTrack()).ok) return false;
    return live
        ->SetCodecConfig(demux.track().codec, demux.track().codecConfig,
                         demux.track())
        .ok;
  }
  // Feeds video packets [video, until) and the audio due with them.
  void FeedUntil(LiveVideoEntry* live, int64_t until) {
    until = std::min(until, demux.sampleCount());
    for (; video < until; ++video) {
      EncodedPacket pkt;
      ASSERT_TRUE(demux.ReadPacket(video, &pkt).ok);
      ASSERT_TRUE(live->AppendPacket(pkt).ok);
      while (true) {
        EncodedPacket ap;
        if (!demux.ReadAudioPacket(audio, &ap).ok) break;
        if (ap.ptsUs > pkt.ptsUs + 50000) break;
        ASSERT_TRUE(live->AppendAudioPacket(ap).ok);
        ++audio;
      }
    }
  }
};

struct TapGap {
  int64_t sampleIndex = 0;
  double mediaTimeUs = 0;
  double skippedUs = 0;
};

double JsonNumber(const std::string& json, const std::string& name) {
  const std::string key = "\"" + name + "\":";
  const size_t at = json.find(key);
  if (at == std::string::npos) return -1e18;
  return std::strtod(json.c_str() + at + key.size(), nullptr);
}

class GapSink {
 public:
  GapSink() {
    VideoRegistry::Instance().SetEventSink(
        [this](const std::string& type, const std::string& id,
               const std::string& json) {
          if (type != "audioTapGap") return;
          std::lock_guard<std::mutex> lock(mu_);
          gaps_[id].push_back(
              {static_cast<int64_t>(JsonNumber(json, "sampleIndex")),
               JsonNumber(json, "mediaTimeUs"), JsonNumber(json, "skippedUs")});
        });
  }
  ~GapSink() { VideoRegistry::Instance().SetEventSink(nullptr); }
  std::vector<TapGap> Of(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    return gaps_[id];
  }

 private:
  std::mutex mu_;
  std::map<std::string, std::vector<TapGap>> gaps_;
};

// Waits until `samples` stops growing (the tap read everything it can).
int WaitSettled(const std::atomic<int>& samples, int minimum = 1) {
  const auto t0 = std::chrono::steady_clock::now();
  int last = -1;
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const int now = samples.load();
    if (now >= minimum && now == last) break;
    last = now;
  }
  return samples.load();
}

// Pts of the oldest audio packet the entry still holds; -1 when none.
int64_t OldestHeldAudioPts(LiveVideoEntry* live) {
  const AudioTimeline* tl = live->audioTimeline();
  EncodedPacket p;
  for (int64_t i = 0; tl != nullptr && i < tl->size(); ++i) {
    if (live->ReadAudioPacket(i, &p).ok) return p.ptsUs;
  }
  return -1;
}

std::shared_ptr<LiveVideoEntry> IngestedLive(int64_t ringSeconds,
                                             SpoolRetentionMode mode,
                                             double maxSeconds = 0) {
  LiveVideoOptions opts;
  opts.ringUs = ringSeconds * 1000000;
  opts.spool.mode = mode;
  opts.spool.maxSeconds = maxSeconds;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  if (!created.ok()) return nullptr;
  LiveIngestOptions fast;
  fast.includeAudio = true;
  if (!LiveIngest::Run(Fixture("av_h264_aac.mp4"), created.value.get(), fast)
           .ok) {
    return nullptr;
  }
  return created.value;
}

// The source frames a full decode of the clip delivers (priming dropped).
int SourceFrames() {
  auto e = OpenOrSkip("av_h264_aac.mp4");
  AudioPacketReader reader(e);
  EXPECT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  EXPECT_TRUE(dec.Configure(*e->audioTrack(), 1).ok);
  int64_t firstPts = -1;
  int frames = 0;
  EXPECT_EQ(DecodeAll(&dec, &reader, &firstPts, &frames), 1);
  return frames;
}

}  // namespace

TEST(LiveAudioTapTiming, AFullBufferStartsAtTheFirstRealSample) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  GapSink gaps;
  auto live = IngestedLive(10, SpoolRetentionMode::Session);
  ASSERT_NE(live, nullptr);
  // What a decode of the clip from its first packet delivers first.
  auto off = OpenOrSkip("av_h264_aac.mp4");
  AudioPacketReader reader(off);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*off->audioTrack(), 1).ok);
  int64_t firstPts = -1;
  int frames = 0;
  ASSERT_EQ(DecodeAll(&dec, &reader, &firstPts, &frames), 1);

  std::atomic<int> samples{0};
  int64_t mediaStartUs = -1;
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 16000,
                        [&](const float*, int n, int) { samples += n; },
                        &mediaStartUs)
                  .ok);
  WaitSettled(samples);
  tap.Stop();
  EXPECT_NEAR(static_cast<double>(mediaStartUs), static_cast<double>(firstPts),
              1.0);
  EXPECT_EQ(mediaStartUs, FirstRealAudioSampleUs(*live->audioTrack(),
                                                 live->audioTimeline()->startUs()));
  EXPECT_TRUE(gaps.Of(live->id()).empty());
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveAudioTapTiming, ARingOnlyBufferStartsAtTheOldestAudioItKeeps) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  GapSink gaps;
  auto live = IngestedLive(1, SpoolRetentionMode::None);
  ASSERT_NE(live, nullptr);
  const int64_t oldest = OldestHeldAudioPts(live.get());
  ASSERT_GT(oldest, 1'000'000) << "the ring dropped the first seconds";
  std::atomic<int> samples{0};
  int64_t mediaStartUs = -1;
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 16000,
                        [&](const float*, int n, int) { samples += n; },
                        &mediaStartUs)
                  .ok);
  const int got = WaitSettled(samples);
  tap.Stop();
  EXPECT_EQ(mediaStartUs, oldest) << "not 0: the PCM starts where the ring does";
  // The PCM runs from there to the end of the clip (5 s), not longer.
  EXPECT_NEAR(got / 16.0, (5'000'000 - oldest) / 1000.0, 50.0);
  EXPECT_TRUE(gaps.Of(live->id()).empty());
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveAudioTapTiming, ACappedSpoolStartsAtTheOldestAudioItKeeps) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  auto live = IngestedLive(1, SpoolRetentionMode::MaxSeconds, 2);
  ASSERT_NE(live, nullptr);
  const int64_t oldest = OldestHeldAudioPts(live.get());
  ASSERT_GT(oldest, 0);
  std::atomic<int> samples{0};
  int64_t mediaStartUs = -1;
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 16000,
                        [&](const float*, int n, int) { samples += n; },
                        &mediaStartUs)
                  .ok);
  WaitSettled(samples);
  tap.Stop();
  EXPECT_EQ(mediaStartUs, oldest);
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveAudioTapTiming, AudioTheTapSkipsIsReportedAsAGap) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  GapSink gaps;
  LiveVideoOptions opts;
  opts.ringUs = 1000000;
  opts.spool.mode = SpoolRetentionMode::None;
  auto created = VideoRegistry::Instance().CreateLive(opts);
  ASSERT_TRUE(created.ok());
  auto live = created.value;
  ManualFeed feed;
  ASSERT_TRUE(feed.Open(Fixture("av_h264_aac.mp4"), live.get()));
  feed.FeedUntil(live.get(), 15);  // 0.5 s

  // The first callback holds the tap until the test has fed the rest of the
  // clip: the ring moves on and drops the audio the tap needs next.
  std::mutex mu;
  std::condition_variable cv;
  bool entered = false;
  bool release = false;
  std::atomic<int> samples{0};
  int beforeGap = -1;
  int64_t mediaStartUs = -1;
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 16000,
                        [&](const float*, int n, int) {
                          std::unique_lock<std::mutex> lock(mu);
                          if (!entered) {
                            entered = true;
                            cv.notify_all();
                            cv.wait(lock, [&] { return release; });
                            beforeGap = samples.load() + n;
                          }
                          samples += n;
                        },
                        &mediaStartUs)
                  .ok);
  {
    std::unique_lock<std::mutex> lock(mu);
    ASSERT_TRUE(
        cv.wait_for(lock, std::chrono::seconds(3), [&] { return entered; }));
  }
  feed.FeedUntil(live.get(), 1'000'000);
  const int64_t oldest = OldestHeldAudioPts(live.get());
  {
    std::lock_guard<std::mutex> lock(mu);
    release = true;
  }
  cv.notify_all();
  const int got = WaitSettled(samples);
  tap.Stop();

  const auto found = gaps.Of(live->id());
  ASSERT_EQ(found.size(), 1u);
  const TapGap& g = found[0];
  EXPECT_EQ(g.sampleIndex, beforeGap)
      << "the gap sits after the PCM delivered so far";
  EXPECT_NEAR(g.mediaTimeUs, static_cast<double>(oldest), 1.0)
      << "the tap resumed at the oldest kept audio";
  // Media time of sample `sampleIndex` without the gap, versus with it.
  const double expectedNoGapUs =
      static_cast<double>(mediaStartUs) + beforeGap * 1e6 / 16000.0;
  EXPECT_NEAR(g.skippedUs, g.mediaTimeUs - expectedNoGapUs, 1000.0);
  EXPECT_GT(g.skippedUs, 500000.0);
  // After the gap the PCM runs to the end of the clip (ms).
  EXPECT_NEAR((got - g.sampleIndex) / 16.0, 5000.0 - g.mediaTimeUs / 1000.0, 50.0);
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveAudioTapTiming, TheResampledLengthMatchesTheSourceDuration) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  auto live = IngestedLive(10, SpoolRetentionMode::Session);
  ASSERT_NE(live, nullptr);
  const int source = SourceFrames();
  ASSERT_GT(source, 200000);
  std::atomic<int> samples{0};
  LiveAudioTap tap;
  ASSERT_TRUE(
      tap.Start(live, 16000, [&](const float*, int n, int) { samples += n; })
          .ok);
  const int got = WaitSettled(samples, source / 3 - 2000);
  tap.Stop();
  // 48 kHz -> 16 kHz: a third, without losing a fraction per chunk.
  EXPECT_NEAR(got, source / 3.0, 1.0);
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveAudioTapTiming, ATargetRateOfZeroKeepsTheSourceRate) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "missing fixture";
  auto live = IngestedLive(10, SpoolRetentionMode::Session);
  ASSERT_NE(live, nullptr);
  std::atomic<int> rate{0};
  std::atomic<int> samples{0};
  LiveAudioTap tap;
  ASSERT_TRUE(tap.Start(live, 0, [&](const float*, int n, int sr) {
                   rate = sr;
                   samples += n;
                 }).ok);
  WaitSettled(samples);
  tap.Stop();
  EXPECT_EQ(rate.load(), 48000);
  VideoRegistry::Instance().Release(live->id());
}
