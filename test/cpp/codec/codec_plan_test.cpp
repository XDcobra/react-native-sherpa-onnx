#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecTypes.h"

#include <algorithm>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::codec;

namespace {

Provider Make(const char* name, Tier tier, Origin origin, const char* codec,
              int maxW, int maxH, bool available = true,
              Reason unavail = Reason::None, int rank = 0) {
  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Decode;
  p.codec = codec;
  p.tier = tier;
  p.origin = origin;
  p.name = name;
  p.caps.maxW = maxW;
  p.caps.maxH = maxH;
  p.caps.measuredFps1080Low = kDefaultMeasuredFps1080Low;
  p.available = available;
  p.unavailableReason = unavail;
  p.rank = rank;
  return p;
}

Request Req(Policy policy, const char* codec, int w, int h, Use use = Use::Cpu) {
  Request r;
  r.media = Media::Video;
  r.dir = Direction::Decode;
  r.use = use;
  r.stream.codec = codec;
  r.stream.width = w;
  r.stream.height = h;
  r.stream.fps = 30;
  r.policy = policy;
  r.ownerKey = "vid_off_test";
  return r;
}

std::vector<std::string> StepNames(const Plan& p) {
  std::vector<std::string> n;
  for (const auto& s : p.steps) n.push_back(s.provider->name);
  return n;
}

}  // namespace

class CodecPlanTest : public ::testing::Test {
 protected:
  void SetUp() override {
    CodecRuntime::Instance().ResetForTest();
    catalog_.Register(Make("c2.mtk.avc.decoder", Tier::Hardware, Origin::Platform,
                           "h264", 1920, 1088, true, Reason::None, 0));
    catalog_.Register(Make("c2.android.avc.decoder", Tier::Software,
                           Origin::Platform, "h264", 1920, 1088, true,
                           Reason::None, kRankLastResort));
    catalog_.Register(Make("ffmpeg.h264", Tier::Software, Origin::Bundled,
                           "h264", 7680, 4320, true, Reason::None, 0));
    catalog_.Register(Make("c2.android.hevc.decoder", Tier::Software,
                           Origin::Platform, "hevc", 1920, 1088, true,
                           Reason::None, kRankLastResort));
    catalog_.Register(Make("ffmpeg.hevc", Tier::Software, Origin::Bundled,
                           "hevc", 7680, 4320, false, Reason::Disabled));
  }
  void TearDown() override { CodecRuntime::Instance().ResetForTest(); }
  CodecCatalog catalog_;
};

TEST_F(CodecPlanTest, HardwareOnlyUsesHw) {
  auto plan = MakePlan(Req(Policy::Hardware, "h264", 1920, 1080), catalog_);
  ASSERT_EQ(plan.steps.size(), 1u);
  EXPECT_EQ(plan.steps[0].provider->name, "c2.mtk.avc.decoder");
}

// Software video decode is the bundled FFmpeg decoder; a platform software
// codec (Google MediaCodec) is only the last resort behind it.
TEST_F(CodecPlanTest, SoftwareOrdersBundledThenPlatform) {
  auto plan = MakePlan(Req(Policy::Software, "h264", 1920, 1080), catalog_);
  ASSERT_EQ(StepNames(plan),
            (std::vector<std::string>{"ffmpeg.h264", "c2.android.avc.decoder"}));
}

TEST_F(CodecPlanTest, PreferHardwareIsHwThenBundledThenPlatformSw) {
  auto plan =
      MakePlan(Req(Policy::PreferHardware, "h264", 1920, 1080), catalog_);
  ASSERT_EQ(StepNames(plan),
            (std::vector<std::string>{"c2.mtk.avc.decoder", "ffmpeg.h264",
                                      "c2.android.avc.decoder"}));
}

// A platform software decoder that is not a last-resort codec (VideoToolbox
// software on iOS) keeps its place ahead of the bundled decoder.
TEST_F(CodecPlanTest, PlatformSoftwareWithoutLastResortRankStaysFirst) {
  CodecCatalog ios;
  ios.Register(Make("vt.sw", Tier::Software, Origin::Platform, "h264", 8192,
                    8192));
  ios.Register(Make("ffmpeg.h264", Tier::Software, Origin::Bundled, "h264", 7680,
                    4320));
  auto plan = MakePlan(Req(Policy::Software, "h264", 1920, 1080), ios);
  ASSERT_EQ(StepNames(plan), (std::vector<std::string>{"vt.sw", "ffmpeg.h264"}));
}

// 10-bit stream: the 8-bit platform decoders are skipped by capability, the
// bundled decoder (10-bit capable) is the plan.
TEST_F(CodecPlanTest, TenBitSkipsEightBitPlatformDecoders) {
  catalog_.ReplaceAll([&] {
    auto all = catalog_.All();
    for (auto& p : all) {
      if (p.origin == Origin::Bundled) p.caps.maxBitDepth = 10;
    }
    return all;
  }());
  Request r = Req(Policy::PreferHardware, "h264", 1920, 1080);
  r.stream.bitDepth = 10;
  auto plan = MakePlan(r, catalog_);
  ASSERT_EQ(StepNames(plan), (std::vector<std::string>{"ffmpeg.h264"}));
  bool sawBitDepth = false;
  for (const auto& s : plan.skipped) {
    if (s.provider == "c2.mtk.avc.decoder") {
      EXPECT_EQ(s.reason, Reason::UnsupportedStream);
      sawBitDepth = true;
    }
  }
  EXPECT_TRUE(sawBitDepth);
}

// The preview plans with Use::Display and follows the same order as decode:
// hardware, then the bundled decoder, the Google software codecs last.
TEST_F(CodecPlanTest, DisplayOrdersHwThenBundledThenPlatformSw) {
  auto plan = MakePlan(
      Req(Policy::PreferHardware, "h264", 1920, 1080, Use::Display), catalog_);
  ASSERT_EQ(StepNames(plan),
            (std::vector<std::string>{"c2.mtk.avc.decoder", "ffmpeg.h264",
                                      "c2.android.avc.decoder"}));
}

// 10-bit HEVC (Main10) in the preview: the 8-bit hardware and Google rows are
// skipped by capability and the bundled decoder is the only step.
TEST_F(CodecPlanTest, DisplayTenBitSkipsEightBitRowsAndPicksFfmpeg) {
  catalog_.Register(Make("c2.mtk.hevc.decoder", Tier::Hardware,
                         Origin::Platform, "hevc", 3840, 2160));
  auto all = catalog_.All();
  for (auto& p : all) {
    if (p.name == "ffmpeg.hevc") {
      p.available = true;
      p.unavailableReason = Reason::None;
      p.caps.maxBitDepth = 10;
    }
  }
  catalog_.ReplaceAll(all);
  Request r = Req(Policy::PreferHardware, "hevc", 1280, 720, Use::Display);
  r.stream.bitDepth = 10;
  auto plan = MakePlan(r, catalog_);
  ASSERT_EQ(StepNames(plan), (std::vector<std::string>{"ffmpeg.hevc"}));
}

// Main10 and the decoder's listed profiles (G3): the platform row's CPU /
// display sink stays 8-bit, the GPU input path takes the profile depth.
TEST_F(CodecPlanTest, MainTenHardwareOnlyForGpuInput) {
  auto withHevc = [&](CodecCatalog& c, int hwGpuDepth) {
    Provider hw = Make("c2.mtk.hevc.decoder", Tier::Hardware, Origin::Platform, "hevc",
                       3840, 2160);
    hw.caps.maxBitDepthGpu = hwGpuDepth;
    c.Register(hw);
    Provider sw = Make("ffmpeg.hevc", Tier::Software, Origin::Bundled, "hevc", 7680, 4320);
    sw.caps.maxBitDepth = 10;
    c.Register(sw);
  };
  auto req = [](bool gpu, Use use) {
    Request r = Req(Policy::PreferHardware, "hevc", 1920, 1080, use);
    r.stream.bitDepth = 10;
    r.stream.gpuInput = gpu;
    return r;
  };
  // No Main10 listed (the emulator): FFmpeg for every kind of request.
  {
    CodecCatalog c;
    withHevc(c, 8);
    EXPECT_EQ(StepNames(MakePlan(req(false, Use::Cpu), c)),
              (std::vector<std::string>{"ffmpeg.hevc"}));
    EXPECT_EQ(StepNames(MakePlan(req(true, Use::Cpu), c)),
              (std::vector<std::string>{"ffmpeg.hevc"}));
  }
  // Main10 listed: hardware first for the GPU input, FFmpeg as before for
  // the CPU and display sinks.
  {
    CodecCatalog c;
    withHevc(c, 10);
    EXPECT_EQ(StepNames(MakePlan(req(true, Use::Cpu), c)),
              (std::vector<std::string>{"c2.mtk.hevc.decoder", "ffmpeg.hevc"}));
    EXPECT_EQ(StepNames(MakePlan(req(false, Use::Cpu), c)),
              (std::vector<std::string>{"ffmpeg.hevc"}));
    EXPECT_EQ(StepNames(MakePlan(req(false, Use::Display), c)),
              (std::vector<std::string>{"ffmpeg.hevc"}));
  }
}

// A stream below the hardware decoder's minimum size: Google's software
// decoder accepts packets but never emits frame 0, so the bundled decoder
// must come first.
TEST_F(CodecPlanTest, DisplayTinyStreamPicksFfmpegNotGoogleDecoder) {
  auto all = catalog_.All();
  for (auto& p : all) {
    if (p.name == "c2.mtk.avc.decoder") p.caps.minW = 64;
  }
  catalog_.ReplaceAll(all);
  auto plan = MakePlan(
      Req(Policy::PreferHardware, "h264", 16, 32, Use::Display), catalog_);
  ASSERT_GE(plan.steps.size(), 1u);
  EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.h264");
  EXPECT_EQ(plan.steps.back().provider->name, "c2.android.avc.decoder");
}

TEST_F(CodecPlanTest, CapsSkipUnsupportedStream) {
  auto plan = MakePlan(Req(Policy::Software, "h264", 3840, 2160), catalog_);
  ASSERT_EQ(StepNames(plan), (std::vector<std::string>{"ffmpeg.h264"}));
  ASSERT_FALSE(plan.skipped.empty());
  EXPECT_EQ(plan.skipped[0].provider, "c2.android.avc.decoder");
  EXPECT_EQ(plan.skipped[0].reason, Reason::UnsupportedStream);
}

TEST_F(CodecPlanTest, DisabledProviderSkipped) {
  auto plan = MakePlan(Req(Policy::Software, "hevc", 3840, 2160), catalog_);
  ASSERT_TRUE(plan.steps.empty());
  bool sawDisabled = false;
  for (const auto& s : plan.skipped) {
    if (s.provider == "ffmpeg.hevc") {
      EXPECT_EQ(s.reason, Reason::Disabled);
      sawDisabled = true;
    }
    if (s.provider == "c2.android.hevc.decoder") {
      EXPECT_EQ(s.reason, Reason::UnsupportedStream);
    }
  }
  EXPECT_TRUE(sawDisabled);
}

TEST_F(CodecPlanTest, DisplaySwTooSlowAt4k) {
  auto plan =
      MakePlan(Req(Policy::Software, "h264", 3840, 2160, Use::Display), catalog_);
  bool sawSlow = false;
  for (const auto& s : plan.skipped) {
    if (s.reason == Reason::SwTooSlow) sawSlow = true;
  }
  EXPECT_TRUE(sawSlow);
}

TEST_F(CodecPlanTest, DisplaySwAllowedAt1080p30) {
  auto plan =
      MakePlan(Req(Policy::Software, "h264", 1920, 1080, Use::Display), catalog_);
  ASSERT_FALSE(plan.steps.empty());
  // The bundled decoder leads; the Google codec is the last resort.
  EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.h264");
}

TEST_F(CodecPlanTest, Ios16SoftwareUnavailable) {
  CodecCatalog ios;
  Provider hw = Make("vt.hw", Tier::Unknown, Origin::Platform, "h264", 4096,
                     2160);
  Provider sw = Make("vt.sw", Tier::Software, Origin::Platform, "h264", 4096,
                     2160, false, Reason::OsTooOld);
  ios.Register(hw);
  ios.Register(sw);
  auto plan = MakePlan(Req(Policy::Software, "h264", 1920, 1080), ios);
  ASSERT_TRUE(plan.steps.empty());
  ASSERT_FALSE(plan.skipped.empty());
  EXPECT_EQ(plan.skipped.back().reason, Reason::OsTooOld);
}

TEST_F(CodecPlanTest, Ios16UnknownTierIsPlannedForHardwareAndPrefer) {
  // iOS < 17: VideoToolbox registers `vt.hw` with an unknown tier (the OS picks
  // the unit). The hardware and prefer-hardware policies must still plan it,
  // or an H.264 / HEVC export and the hardware display path have no codec.
  CodecCatalog ios;
  ios.Register(Make("vt.hw", Tier::Unknown, Origin::Platform, "h264", 4096, 2160));
  ios.Register(Make("vt.sw", Tier::Software, Origin::Platform, "h264", 4096, 2160,
                    false, Reason::OsTooOld));
  for (Policy pol : {Policy::Hardware, Policy::PreferHardware}) {
    auto plan = MakePlan(Req(pol, "h264", 1920, 1080), ios);
    EXPECT_EQ(StepNames(plan), (std::vector<std::string>{"vt.hw"}));
  }
}

TEST_F(CodecPlanTest, Ios174BothTiers) {
  CodecCatalog ios;
  ios.Register(Make("vt.hw", Tier::Hardware, Origin::Platform, "h264", 4096, 2160));
  ios.Register(Make("vt.sw", Tier::Software, Origin::Platform, "h264", 4096, 2160));
  auto plan =
      MakePlan(Req(Policy::PreferHardware, "h264", 1920, 1080), ios);
  ASSERT_EQ(StepNames(plan),
            (std::vector<std::string>{"vt.hw", "vt.sw"}));
}

TEST_F(CodecPlanTest, ResolveCascade) {
  EXPECT_EQ(ResolvePolicy(Policy::Software, Policy::Hardware,
                          Policy::PreferHardware),
            Policy::Software);
  EXPECT_EQ(ResolvePolicy(std::nullopt, Policy::Hardware,
                          Policy::PreferHardware),
            Policy::Hardware);
  EXPECT_EQ(ResolvePolicy(std::nullopt, std::nullopt, Policy::Software),
            Policy::Software);
  EXPECT_EQ(ResolvePolicy(std::nullopt, std::nullopt, std::nullopt),
            Policy::PreferHardware);
}

TEST_F(CodecPlanTest, Vp9SoftwareEncodeUsesBundledLibvpx) {
  CodecCatalog cat;
  Provider enc = Make("ffmpeg.vp9", Tier::Software, Origin::Bundled, "vp9", 7680,
                      4320);
  enc.dir = Direction::Encode;
  cat.Register(enc);
  Request r = Req(Policy::Software, "vp9", 1280, 720, Use::Export);
  r.dir = Direction::Encode;
  auto plan = MakePlan(r, cat);
  ASSERT_EQ(StepNames(plan), (std::vector<std::string>{"ffmpeg.vp9"}));
}

TEST_F(CodecPlanTest, Vp9HardwareWithoutCapsIsEmpty) {
  CodecCatalog cat;
  Provider enc = Make("ffmpeg.vp9", Tier::Software, Origin::Bundled, "vp9", 7680,
                      4320);
  enc.dir = Direction::Encode;
  cat.Register(enc);
  Request r = Req(Policy::Hardware, "vp9", 1280, 720, Use::Export);
  r.dir = Direction::Encode;
  auto plan = MakePlan(r, cat);
  EXPECT_TRUE(plan.steps.empty());
}

TEST_F(CodecPlanTest, ImageHeicApi26NoSteps) {
  CodecCatalog img;
  Provider plat;
  plat.media = Media::Image;
  plat.dir = Direction::Decode;
  plat.codec = "heic";
  plat.tier = Tier::Hardware;
  plat.origin = Origin::Platform;
  plat.name = "AImageDecoder";
  plat.available = false;
  plat.unavailableReason = Reason::OsTooOld;
  img.Register(plat);
  Request r;
  r.media = Media::Image;
  r.dir = Direction::Decode;
  r.use = Use::Cpu;
  r.stream.codec = "heic";
  r.policy = Policy::PreferHardware;
  r.ownerKey = "img_off";
  auto plan = MakePlan(r, img);
  EXPECT_TRUE(plan.steps.empty());
  ASSERT_FALSE(plan.skipped.empty());
  EXPECT_EQ(plan.skipped[0].reason, Reason::OsTooOld);
}

namespace {

// The codec list of a MediaTek phone (Android 16): every hardware codec twice,
// as a Codec2 name and as the legacy OMX name of the same component, plus the
// secure variants and the Google software codecs.
std::vector<Provider> PhoneCodecs(Direction dir) {
  std::vector<Provider> out;
  auto add = [&](const char* name, Tier tier, Origin origin, int maxW, int maxH,
                 int rank = 0) {
    Provider p;
    p.media = Media::Video;
    p.dir = dir;
    p.codec = "h264";
    p.tier = tier;
    p.origin = origin;
    p.name = name;
    p.caps.maxW = maxW;
    p.caps.maxH = maxH;
    p.caps.measuredFps1080Low = kDefaultMeasuredFps1080Low;
    p.rank = rank;
    out.push_back(p);
  };
  const bool dec = dir == Direction::Decode;
  const int sw = kRankLastResort;
  if (dec) {
    // Listed the way MediaCodecList returns them, Codec2 first. The planner
    // must not depend on this order.
    add("c2.mtk.avc.decoder", Tier::Hardware, Origin::Platform, 4096, 2176);
    add("OMX.MTK.VIDEO.DECODER.AVC", Tier::Hardware, Origin::Platform, 4096, 2176);
    add("c2.mtk.avc.decoder.secure", Tier::Hardware, Origin::Platform, 1920, 1088);
    add("OMX.MTK.VIDEO.DECODER.AVC.secure", Tier::Hardware, Origin::Platform, 1920, 1088);
    add("c2.android.avc.decoder", Tier::Software, Origin::Platform, 1920, 1088, sw);
    add("OMX.google.h264.decoder", Tier::Software, Origin::Platform, 1920, 1088, sw);
    add("ffmpeg.h264", Tier::Software, Origin::Bundled, 7680, 4320);
  } else {
    add("c2.mtk.avc.encoder", Tier::Hardware, Origin::Platform, 3840, 2176);
    add("OMX.MTK.VIDEO.ENCODER.AVC", Tier::Hardware, Origin::Platform, 3840, 2176);
    add("c2.mtk.avc.encoder.secure", Tier::Hardware, Origin::Platform, 3840, 2176);
    add("c2.android.avc.encoder", Tier::Software, Origin::Platform, 1808, 1808);
    add("OMX.google.h264.encoder", Tier::Software, Origin::Platform, 1808, 1808);
  }
  return out;
}

Request ReqDir(Direction dir, Policy policy) {
  Request r = Req(policy, "h264", 1280, 720);
  r.dir = dir;
  return r;
}

void Fill(CodecCatalog* c, std::vector<Provider> list, size_t rotate,
          bool reverse) {
  if (reverse) std::reverse(list.begin(), list.end());
  if (!list.empty()) {
    std::rotate(list.begin(), list.begin() + rotate % list.size(), list.end());
  }
  for (auto& p : list) c->Register(std::move(p));
}

}  // namespace

// Codec2 before the legacy OMX name of the same codec, whatever order the
// platform listed them in (the order used to be the byte order of the names,
// where "OMX" sorts before "c2"). OMX stays as the next candidate.
TEST(CodecPlanOrderTest, DecodeHardwarePrefersCodec2ThenOmx) {
  const std::vector<std::string> want = {
      "c2.mtk.avc.decoder",           "OMX.MTK.VIDEO.DECODER.AVC",
      "c2.mtk.avc.decoder.secure",    "OMX.MTK.VIDEO.DECODER.AVC.secure",
      "ffmpeg.h264",                  "c2.android.avc.decoder",
      "OMX.google.h264.decoder"};
  for (bool reverse : {false, true}) {
    for (size_t rot = 0; rot < 7; ++rot) {
      CodecCatalog cat;
      Fill(&cat, PhoneCodecs(Direction::Decode), rot, reverse);
      auto plan = MakePlan(ReqDir(Direction::Decode, Policy::PreferHardware), cat);
      EXPECT_EQ(StepNames(plan), want) << "rotate=" << rot << " reverse=" << reverse;
    }
  }
}

TEST(CodecPlanOrderTest, EncodeHardwarePrefersCodec2ThenOmx) {
  const std::vector<std::string> want = {
      "c2.mtk.avc.encoder", "OMX.MTK.VIDEO.ENCODER.AVC",
      "c2.mtk.avc.encoder.secure", "c2.android.avc.encoder",
      "OMX.google.h264.encoder"};
  for (bool reverse : {false, true}) {
    for (size_t rot = 0; rot < 5; ++rot) {
      CodecCatalog cat;
      Fill(&cat, PhoneCodecs(Direction::Encode), rot, reverse);
      auto plan = MakePlan(ReqDir(Direction::Encode, Policy::PreferHardware), cat);
      EXPECT_EQ(StepNames(plan), want) << "rotate=" << rot << " reverse=" << reverse;
    }
  }
}

// A secure codec never leads, and a device with only OMX names still gets them.
TEST(CodecPlanOrderTest, SecureNeverFirstAndOmxOnlyDeviceStillWorks) {
  std::vector<Provider> omxOnly;
  for (auto& p : PhoneCodecs(Direction::Decode)) {
    if (p.name.rfind("c2.mtk", 0) != 0) omxOnly.push_back(p);
  }
  CodecCatalog cat;
  Fill(&cat, omxOnly, 0, true);
  auto plan = MakePlan(ReqDir(Direction::Decode, Policy::Hardware), cat);
  EXPECT_EQ(StepNames(plan),
            (std::vector<std::string>{"OMX.MTK.VIDEO.DECODER.AVC",
                                      "OMX.MTK.VIDEO.DECODER.AVC.secure"}));
}
