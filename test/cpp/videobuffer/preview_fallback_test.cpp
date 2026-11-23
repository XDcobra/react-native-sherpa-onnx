#include "preview/DisplayDecoderChoice.h"

#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx;
using namespace sherpa_onnx::codec;
using namespace sherpa_onnx::video::preview;

namespace {

Provider Make(const char* name, Tier tier, Origin origin, const char* codec,
              int rank = 0, int maxBitDepth = 8) {
  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Decode;
  p.codec = codec;
  p.tier = tier;
  p.origin = origin;
  p.name = name;
  p.caps.maxW = 7680;
  p.caps.maxH = 4320;
  p.caps.maxBitDepth = maxBitDepth;
  p.rank = rank;
  return p;
}

void Fill(CodecCatalog& c, const char* codec) {
  c.Register(Make("c2.hw.decoder", Tier::Hardware, Origin::Platform, codec));
  c.Register(Make("c2.android.decoder", Tier::Software, Origin::Platform, codec,
                  kRankLastResort));
  c.Register(Make("ffmpeg.codec", Tier::Software, Origin::Bundled, codec, 0, 10));
}

video::VideoTrackInfo Track(video::VideoCodec codec, int w, int h, int depth) {
  video::VideoTrackInfo t;
  t.codec = codec;
  t.codedWidth = w;
  t.codedHeight = h;
  t.bitDepth = depth;
  t.nominalFps.num = 30;
  t.nominalFps.den = 1;
  return t;
}

}  // namespace

TEST(PreviewDisplayRequest, CarriesBitDepthAndDisplayUse) {
  auto r = MakeDisplayRequest(Track(video::VideoCodec::Hevc, 1280, 720, 10),
                              Policy::PreferHardware, "vprev_1");
  EXPECT_EQ(r.use, Use::Display);
  EXPECT_EQ(r.stream.bitDepth, 10);
  EXPECT_EQ(r.stream.width, 1280);
  EXPECT_DOUBLE_EQ(r.stream.fps, 30.0);
  // A track that did not report a depth is 8-bit.
  auto r8 = MakeDisplayRequest(Track(video::VideoCodec::H264, 16, 32, 0),
                               Policy::PreferHardware, "vprev_1");
  EXPECT_EQ(r8.stream.bitDepth, 8);
}

TEST(PreviewDisplayRequest, Main10PlansFfmpegOnly) {
  CodecCatalog cat;
  Fill(cat, "hevc");
  auto r = MakeDisplayRequest(Track(video::VideoCodec::Hevc, 1280, 720, 10),
                              Policy::PreferHardware, "vprev_1");
  auto plan = MakePlan(r, cat);
  ASSERT_EQ(plan.steps.size(), 1u);
  EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.codec");
}

TEST(PreviewDisplayRequest, EightBitPlansHwThenFfmpegThenGoogle) {
  CodecCatalog cat;
  Fill(cat, "h264");
  auto r = MakeDisplayRequest(Track(video::VideoCodec::H264, 1280, 720, 8),
                              Policy::PreferHardware, "vprev_1");
  auto plan = MakePlan(r, cat);
  ASSERT_EQ(plan.steps.size(), 3u);
  EXPECT_EQ(plan.steps[0].provider->name, "c2.hw.decoder");
  EXPECT_EQ(plan.steps[1].provider->name, "ffmpeg.codec");
  EXPECT_EQ(plan.steps[2].provider->name, "c2.android.decoder");
}

TEST(PreviewDisplayFallback, SilentHardwareFallsBackToFfmpegOnce) {
  CodecCatalog cat;
  Fill(cat, "h264");
  auto r = MakeDisplayRequest(Track(video::VideoCodec::H264, 1280, 720, 8),
                              Policy::PreferHardware, "vprev_1");
  auto plan = MakePlan(r, cat);
  DisplayFallback fb;
  const auto* next = fb.Next(plan, "c2.hw.decoder");
  ASSERT_NE(next, nullptr);
  EXPECT_EQ(next->name, "ffmpeg.codec");
  EXPECT_TRUE(fb.used());
  // The second failure (the bundled decoder too) has nowhere to go.
  EXPECT_EQ(fb.Next(plan, "ffmpeg.codec"), nullptr);
}

TEST(PreviewDisplayFallback, SoftwareFailureHasNoFallback) {
  CodecCatalog cat;
  Fill(cat, "h264");
  auto r = MakeDisplayRequest(Track(video::VideoCodec::H264, 1280, 720, 8),
                              Policy::Software, "vprev_1");
  auto plan = MakePlan(r, cat);
  DisplayFallback fb;
  // Running on the bundled decoder already: software is the end of the line.
  EXPECT_EQ(fb.Next(plan, "ffmpeg.codec"), nullptr);
  EXPECT_FALSE(fb.used());
}

TEST(PreviewDisplayFallback, HardwareOnlyPolicyHasNoFallback) {
  CodecCatalog cat;
  Fill(cat, "h264");
  auto r = MakeDisplayRequest(Track(video::VideoCodec::H264, 1280, 720, 8),
                              Policy::Hardware, "vprev_1");
  auto plan = MakePlan(r, cat);
  DisplayFallback fb;
  EXPECT_EQ(fb.Next(plan, "c2.hw.decoder"), nullptr);
  EXPECT_FALSE(fb.used());
}

TEST(SilenceWatchdogTest, FiresOnceWhenInputGetsNoOutput) {
  SilenceWatchdog w(1'000'000'000LL);
  EXPECT_FALSE(w.Silent(5'000'000'000LL));  // no input yet
  w.OnInput(10'000'000'000LL);
  w.OnInputRefused();  // the decoder stopped taking input
  EXPECT_FALSE(w.Silent(10'500'000'000LL));
  EXPECT_TRUE(w.Silent(11'100'000'000LL));
  EXPECT_FALSE(w.Silent(12'000'000'000LL));  // reported once
}

// A decoder behind a B-frame stream is silent until it holds enough packets.
// While it still takes input and few packets went in, silence is not failure.
TEST(SilenceWatchdogTest, HealthyReorderDelayIsNotSilence) {
  SilenceWatchdog w(1'000'000'000LL);
  for (int i = 0; i < 16; ++i) w.OnInput(10'000'000'000LL + i);
  EXPECT_FALSE(w.Silent(20'000'000'000LL));
  w.OnOutput();
  EXPECT_FALSE(w.Silent(30'000'000'000LL));
}

TEST(SilenceWatchdogTest, ManyPacketsWithoutOutputIsSilence) {
  SilenceWatchdog w(1'000'000'000LL);
  for (int i = 0; i < SilenceWatchdog::kMinInputs; ++i) {
    w.OnInput(10'000'000'000LL + i);
  }
  EXPECT_TRUE(w.Silent(11'100'000'000LL));
}

TEST(SilenceWatchdogTest, EndOfStreamWithoutOutputIsSilence) {
  SilenceWatchdog w(1'000'000'000LL);
  w.OnInput(10'000'000'000LL);
  w.OnNoMoreInput();
  EXPECT_TRUE(w.Silent(11'100'000'000LL));
}

TEST(SilenceWatchdogTest, OutputSatisfiesIt) {
  SilenceWatchdog w(1'000'000'000LL);
  w.OnInput(0);
  w.OnOutput();
  EXPECT_FALSE(w.Silent(5'000'000'000LL));
  w.OnInput(6'000'000'000LL);
  EXPECT_FALSE(w.Silent(9'000'000'000LL));
}

TEST(SilenceWatchdogTest, FlushDisarmsUntilNewInput) {
  SilenceWatchdog w(1'000'000'000LL);
  w.OnInput(0);
  w.OnFlush();
  EXPECT_FALSE(w.Silent(5'000'000'000LL));
  w.OnInput(6'000'000'000LL);
  w.OnInputRefused();
  EXPECT_TRUE(w.Silent(7'500'000'000LL));
}
