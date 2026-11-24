#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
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
    int64_t decodedMs = 0;
  };
  std::vector<Event> events;
  auto st = VideoAudioExtractor::Run(
      opened.value, opts, out, nullptr,
      [&](int percent, int64_t decodedMs) {
        events.push_back({percent, decodedMs});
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
