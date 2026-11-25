#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "preview/AudioFeeder.h"
#include "preview/Renderers.h"
#include "core/Uuid.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace sherpa_onnx::video;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) {
  std::ifstream in(p);
  return in.good();
}

std::string TmpF32() {
  return std::string("/tmp/vid_aud_") + UuidV4() + ".f32";
}

int64_t FileSamples(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return 0;
  return static_cast<int64_t>(in.tellg()) / static_cast<int64_t>(sizeof(float));
}

}  // namespace

TEST(AudioExtract, DurationWithinOnePacket) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_h264_aac.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string out = TmpF32();
  AudioExtractOptions opts;
  opts.targetSampleRate = 16000;
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(r.sampleRate, 16000);
  EXPECT_EQ(r.sourceSampleRate, 48000);
  EXPECT_EQ(r.sourceChannels, 2);
  const int64_t durUs = opened.value->audioTimeline()->endUs() -
                        opened.value->audioTimeline()->startUs();
  const int64_t expect = durUs * 16000 / 1000000;
  // ±2 AAC frames after 48 kHz → 16 kHz, covering encoder delay/padding.
  EXPECT_NEAR(r.numSamples, expect, 2048 * 16000 / 48000 + 64);
  EXPECT_EQ(FileSamples(out), r.numSamples);
  std::remove(out.c_str());
}

TEST(AudioExtract, LateAudioMediaStart) {
  if (!Exists(Fixture("av_audio_late.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_audio_late.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string out = TmpF32();
  AudioExtractOptions opts;
  opts.targetSampleRate = 16000;
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_GE(r.mediaStartUs, 400000);
  EXPECT_LE(r.mediaStartUs, 600000);
  std::remove(out.c_str());
}

TEST(AudioExtract, ProgressPercentAdvances) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_h264_aac.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string out = TmpF32();
  AudioExtractOptions opts;
  opts.targetSampleRate = 16000;
  AudioExtractResult r;
  struct Event {
    int percent = 0;
    int64_t decodedUs = 0;
  };
  std::vector<Event> events;
  auto st = VideoAudioExtractor::Run(
      opened.value, opts, out, nullptr,
      [&](int percent, int64_t decodedUs) {
        events.push_back({percent, decodedUs});
      },
      &r);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back().percent, 100);
  int maxPercent = 0;
  for (const auto& e : events) {
    EXPECT_GE(e.percent, 0);
    EXPECT_LE(e.percent, 100);
    if (e.percent > maxPercent) {
      maxPercent = e.percent;
    }
  }
  EXPECT_EQ(maxPercent, 100);
  // The last event reports the decoded time in microseconds: the length of the audio.
  const int64_t audioUs = r.numSamples * 1000000 / r.sampleRate;
  EXPECT_NEAR(static_cast<double>(events.back().decodedUs), static_cast<double>(audioUs), 100000.0);
  std::remove(out.c_str());
}

TEST(AudioExtract, RangeTrim) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_h264_aac.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok());
  const std::string out = TmpF32();
  AudioExtractOptions opts;
  opts.rangeStartUs = 1000000;
  opts.rangeEndUs = 2000000;
  opts.targetSampleRate = 16000;
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(r.mediaStartUs, 1000000);
  EXPECT_NEAR(r.numSamples, 16000, 400);
  std::remove(out.c_str());
}

TEST(AudioExtract, CancelUnlinks) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_h264_aac.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok());
  const std::string out = TmpF32();
  std::atomic<bool> cancel{true};
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, {}, out, &cancel, nullptr, &r);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrCancelled);
  EXPECT_FALSE(Exists(out));
}

TEST(AudioExtract, UnsupportedAc3) {
  if (!Exists(Fixture("av_h264_ac3.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_h264_ac3.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok());
  const std::string out = TmpF32();
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, {}, out, nullptr, nullptr, &r);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrAudioCodecUnsupported);
}

TEST(AudioExtract, TempFileSweep) {
  VideoRegistry::Instance().SetCacheDir("/tmp/vb_extract_sweep");
  const std::string orphan =
      std::string("/tmp/vb_extract_sweep/vid_aud_") + UuidV4() + ".f32";
  {
    std::ofstream out(orphan, std::ios::binary);
    float z = 0;
    out.write(reinterpret_cast<const char*>(&z), sizeof(z));
  }
  ASSERT_TRUE(Exists(orphan));
  const int n = VideoRegistry::Instance().SweepOrphans(-1);
  EXPECT_GE(n, 1);
  EXPECT_FALSE(Exists(orphan));
}

TEST(AudioExtract, NoAudioTrack) {
  if (!Exists(Fixture("h264_gop15_b.mp4"))) {
    GTEST_SKIP();
  }
  auto opened = OfflineVideoEntry::OpenFile(Fixture("h264_gop15_b.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok());
  const std::string out = TmpF32();
  AudioExtractResult r;
  auto st = VideoAudioExtractor::Run(opened.value, {}, out, nullptr, nullptr, &r);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrNoAudioTrack);
}

// The extractor hands over exactly the frames of the requested range
// [start, end): a range of N frames at the output rate gives N frames, not N + 1.
TEST(AudioExtract, RangeDeliversExactlyTheRequestedFrames) {
  const char* files[] = {"av_h264_aac.mp4", "av_clicks_aac.mp4", "av_clicks_opus.mkv",
                         "av_clicks_mp3.mp4", "av_ramp_aac.mp4", "audio_only.m4a"};
  int checked = 0;
  for (const char* f : files) {
    if (!Exists(Fixture(f))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(f), "/tmp");
    if (!opened.ok() || opened.value->audioTimeline() == nullptr) continue;
    const int64_t audioStart = opened.value->audioTimeline()->startUs();
    const int64_t audioEnd = opened.value->audioTimeline()->endUs();
    for (int rate : {0, 16000, 44100}) {
      for (int64_t offset : {0LL, 100000LL, 78667LL, 1000000LL}) {
        for (int64_t len : {500000LL, 1000000LL}) {
          // Codec priming sits before pts 0 and is not decodable; start at 0.
          const int64_t s = std::max<int64_t>(audioStart, 0) + offset;
          if (s + len > audioEnd) continue;
          const std::string out = TmpF32();
          AudioExtractOptions opts;
          opts.rangeStartUs = s;
          opts.rangeEndUs = s + len;
          opts.targetSampleRate = rate;
          AudioExtractResult r;
          auto st = VideoAudioExtractor::Run(opened.value, opts, out, nullptr, nullptr, &r);
          ASSERT_TRUE(st.ok) << f << " " << st.errorMessage;
          const int64_t expected = len * r.sampleRate / 1000000;
          printf("RANGE %s rate=%d src=%d start=%lld len=%lld got=%lld expected=%lld diff=%lld\n",
                 f, r.sampleRate, r.sourceSampleRate, (long long)s, (long long)len,
                 (long long)r.numSamples, (long long)expected,
                 (long long)(r.numSamples - expected));
          EXPECT_EQ(r.numSamples, expected)
              << f << " rate=" << r.sampleRate << " start=" << s << " len=" << len;
          EXPECT_EQ(FileSamples(out), r.numSamples);
          std::remove(out.c_str());
          ++checked;
        }
      }
    }
  }
  EXPECT_GT(checked, 0);
}

namespace {

std::vector<float> ReadF32(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  std::vector<float> v;
  if (!in) return v;
  v.resize(static_cast<size_t>(in.tellg()) / sizeof(float));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
  return v;
}

}  // namespace

// The audio timeline of an AAC clip starts before 0 (the encoder priming, about
// -21333 us at 48 kHz): its first packet carries samples that are dropped. A range
// that starts there starts at the first real sample, which is media time 0: the
// same samples as a range from 0, `mediaStartUs` where the first sample is, and the
// range's frame count counted from there.
TEST(AudioExtract, AacPrimingRangeStartsAtTheFirstRealSample) {
  int checked = 0;
  for (const char* f : {"av_clicks_aac.mp4", "av_h264_aac.mp4", "av_ramp_aac.mp4", "audio_only.m4a",
                        "av_clicks_aac_at.mp4"}) {
    if (!Exists(Fixture(f))) continue;
    auto opened = OfflineVideoEntry::OpenFile(Fixture(f), "/tmp");
    if (!opened.ok() || opened.value->audioTimeline() == nullptr) continue;
    const int64_t audioStart = opened.value->audioTimeline()->startUs();
    if (audioStart >= 0) continue;  // no priming before 0 in this file
    const int64_t endUs = 1000000;
    const std::string outA = TmpF32();
    const std::string outB = TmpF32();
    AudioExtractOptions a;
    a.rangeStartUs = audioStart;  // what the file reports as where its audio starts
    a.rangeEndUs = endUs;
    AudioExtractResult ra;
    ASSERT_TRUE(VideoAudioExtractor::Run(opened.value, a, outA, nullptr, nullptr, &ra).ok) << f;
    AudioExtractOptions b = a;
    b.rangeStartUs = 0;
    AudioExtractResult rb;
    ASSERT_TRUE(VideoAudioExtractor::Run(opened.value, b, outB, nullptr, nullptr, &rb).ok) << f;
    // Same sound, same position in media time, whichever way the range starts.
    EXPECT_EQ(ra.mediaStartUs, rb.mediaStartUs) << f;
    EXPECT_GE(ra.mediaStartUs, 0) << f << " the first real sample is not before 0";
    EXPECT_EQ(ra.numSamples, rb.numSamples) << f;
    const auto pa = ReadF32(outA);
    const auto pb = ReadF32(outB);
    ASSERT_EQ(pa.size(), pb.size()) << f;
    EXPECT_EQ(pa, pb) << f;
    // The range's frames from its first real sample to its end: exact.
    const int64_t expected =
        ((endUs - ra.mediaStartUs) * ra.sampleRate + 500000) / 1000000;
    EXPECT_NEAR(static_cast<double>(ra.numSamples), static_cast<double>(expected), 1.0) << f;
    // The clicks fixture has a click (2 ms of 4 kHz) at every 100 ms of source time,
    // the first at 0: the first loud sample sits at its media time.
    if (std::string(f) == "av_clicks_aac.mp4") {
      size_t i = 0;
      while (i < pa.size() && std::abs(pa[i]) < 0.3f) ++i;
      ASSERT_LT(i, pa.size());
      const double clickUs =
          static_cast<double>(ra.mediaStartUs) + static_cast<double>(i) * 1e6 / ra.sampleRate;
      EXPECT_NEAR(clickUs, 0.0, 2500.0);
    }
    std::remove(outA.c_str());
    std::remove(outB.c_str());
    ++checked;
  }
  EXPECT_GT(checked, 0) << "no AAC fixture with priming before 0";
}

namespace {

/** Records what the feeder hands to the audio output. */
class RecordingAudio : public sherpa_onnx::video::preview::IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override {}
  void Pause() override {}
  void Flush(uint64_t) override {}
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float* data, int frames, int64_t ptsUs) override {
    if (firstPtsUs == INT64_MIN) {
      firstPtsUs = ptsUs;
      firstBlock.assign(data, data + frames);  // mono fixtures
    }
    total += frames;
    return frames;
  }
  void Close() override {}
  int64_t firstPtsUs = INT64_MIN;
  std::vector<float> firstBlock;
  int64_t total = 0;
};

}  // namespace

// The preview's audio path: a preview that starts at 0 gets the first real sample at
// media time 0 (the encoder priming that sits before it is not played), the click
// that the fixture has at 0 is on the first block.
TEST(AudioFeeder, AacPreviewFromZeroStartsAtTheFirstRealSample) {
  if (!Exists(Fixture("av_clicks_aac.mp4"))) GTEST_SKIP();
  auto opened = OfflineVideoEntry::OpenFile(Fixture("av_clicks_aac.mp4"), "/tmp");
  ASSERT_TRUE(opened.ok());
  const AudioTrackInfo* track = opened.value->audioTrack();
  ASSERT_NE(track, nullptr);
  ASSERT_LT(opened.value->audioTimeline()->startUs(), 0) << "fixture has priming before 0";
  RecordingAudio audio;
  sherpa_onnx::video::preview::AudioFeeder feeder(opened.value, &audio);
  ASSERT_TRUE(feeder.Configure(*track).ok);
  feeder.Start(0, 1);
  for (int i = 0; i < 400 && audio.total < 4800; ++i) feeder.Pump();
  ASSERT_NE(audio.firstPtsUs, INT64_MIN);
  EXPECT_LE(std::llabs(audio.firstPtsUs), 1) << "the first block starts at media time 0";
  size_t i = 0;
  while (i < audio.firstBlock.size() && std::abs(audio.firstBlock[i]) < 0.3f) ++i;
  ASSERT_LT(i, audio.firstBlock.size()) << "the click at 0 is in the first block";
  EXPECT_LT(static_cast<double>(i) * 1e6 / track->sampleRate, 2500.0);
}
