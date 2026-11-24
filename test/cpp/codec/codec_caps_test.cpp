#include "codec/CodecCaps.h"
#include "codec/CodecProfiles.h"
#include "codec/CodecTypes.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::codec;

TEST(CodecCaps, ClassifyRam) {
  const int64_t gb = 1024LL * 1024LL * 1024LL;
  EXPECT_EQ(ClassifyRam(2 * gb), RamClass::Low);
  EXPECT_EQ(ClassifyRam(3 * gb), RamClass::Low);
  EXPECT_EQ(ClassifyRam(4 * gb), RamClass::Mid);
  EXPECT_EQ(ClassifyRam(6 * gb), RamClass::Mid);
  EXPECT_EQ(ClassifyRam(8 * gb), RamClass::High);
  EXPECT_EQ(ClassifyRam(16 * gb), RamClass::VeryHigh);
}

TEST(CodecCaps, TableMatchesPlan) {
  EXPECT_EQ(TableLimit(RamClass::Low, ResourceClass::HwVideoDecodeCpu), 1);
  EXPECT_EQ(TableLimit(RamClass::Low, ResourceClass::PlatformImageDecode), 1);
  EXPECT_EQ(TableLimit(RamClass::Mid, ResourceClass::PlatformImageDecode), 2);
  EXPECT_EQ(TableLimit(RamClass::High, ResourceClass::HwVideoDecodeCpu), 2);
  EXPECT_EQ(TableLimit(RamClass::High, ResourceClass::SwVideoDecode), 2);
  EXPECT_EQ(TableLimit(RamClass::VeryHigh, ResourceClass::HwVideoEncode), 2);
}

TEST(CodecCaps, InitAndHintClamp) {
  auto& caps = CodecCaps::Instance();
  caps.ResetForTest();
  caps.Init(2LL * 1024 * 1024 * 1024);
  EXPECT_EQ(caps.ramClass(), RamClass::Low);
  EXPECT_EQ(caps.Limit(ResourceClass::HwVideoDecodeCpu), 1);
  EXPECT_EQ(caps.Source(ResourceClass::HwVideoDecodeCpu), std::string("auto"));

  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Decode;
  p.tier = Tier::Hardware;
  p.caps.maxInstancesHint = 15;
  caps.ApplyInstanceHints({p});
  EXPECT_EQ(caps.Limit(ResourceClass::HwVideoDecodeCpu), 1);

  Provider implausible;
  implausible.media = Media::Video;
  implausible.dir = Direction::Decode;
  implausible.tier = Tier::Hardware;
  implausible.caps.maxInstancesHint = 99;
  caps.ApplyInstanceHints({implausible});
  EXPECT_EQ(caps.Limit(ResourceClass::HwVideoDecodeCpu), 1);

  Provider zero;
  zero.media = Media::Video;
  zero.dir = Direction::Decode;
  zero.tier = Tier::Hardware;
  zero.caps.maxInstancesHint = 0;
  caps.ApplyInstanceHints({zero});
  EXPECT_EQ(caps.Limit(ResourceClass::HwVideoDecodeCpu), 1);
}

TEST(CodecCaps, OverrideClampAndSource) {
  auto& caps = CodecCaps::Instance();
  caps.ResetForTest();
  caps.Init(8LL * 1024 * 1024 * 1024);
  auto bad = caps.SetOverride(ResourceClass::HwVideoEncode, 0);
  EXPECT_FALSE(bad.ok);
  EXPECT_EQ(bad.errorCode, kErrCodecInvalidArgument);
  auto bad2 = caps.SetOverride(ResourceClass::HwVideoEncode, 5);
  EXPECT_FALSE(bad2.ok);
  ASSERT_TRUE(caps.SetOverride(ResourceClass::HwVideoEncode, 3).ok);
  EXPECT_EQ(caps.Limit(ResourceClass::HwVideoEncode), 3);
  EXPECT_EQ(caps.Source(ResourceClass::HwVideoEncode), std::string("override"));
  caps.ClearOverrides();
  EXPECT_EQ(caps.Source(ResourceClass::HwVideoEncode), std::string("auto"));
}

TEST(CodecCaps, StreamFitsAlignmentAndBlocks) {
  ProviderCaps c;
  c.maxW = 1920;
  c.maxH = 1088;
  c.widthAlign = 16;
  c.heightAlign = 16;
  c.blockW = 16;
  c.blockH = 16;
  c.maxBlocks = 8160;
  StreamCaps s;
  s.width = 1920;
  s.height = 1088;
  EXPECT_TRUE(StreamFits(c, s));
  s.width = 1921;
  EXPECT_FALSE(StreamFits(c, s));
  s.width = 1920;
  s.height = 2160;
  EXPECT_FALSE(StreamFits(c, s));
  s.width = 3840;
  s.height = 2160;
  EXPECT_FALSE(StreamFits(c, s));
}

// Real catalog values of a Galaxy A03 (Spreadtrum) HEVC encoder: 16-aligned,
// and MediaCodecInfo.isSizeSupported says no to 640x360 and 1920x1080 although
// the encoder pads them to 640x368 and 1920x1088 and encodes them.
TEST(CodecCaps, StreamFitsPadsToAlignment) {
  ProviderCaps c;
  c.minW = 176;
  c.minH = 144;
  c.maxW = 1920;
  c.maxH = 3840;
  c.widthAlign = 16;
  c.heightAlign = 16;
  StreamCaps s;
  s.width = 640;
  s.height = 360;
  EXPECT_TRUE(StreamFits(c, s));
  s.width = 1920;
  s.height = 1080;
  EXPECT_TRUE(StreamFits(c, s));
  s.height = 1088;
  EXPECT_TRUE(StreamFits(c, s));
  s.width = 1280;
  s.height = 720;
  EXPECT_TRUE(StreamFits(c, s));
  // Padding still counts against the upper limits and block budget.
  s.width = 1921;
  s.height = 1080;
  std::string why;
  EXPECT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(why, "max-width");
  s.width = 3840;
  s.height = 2160;
  EXPECT_FALSE(StreamFits(c, s));
  // The lower limits use the real size.
  s.width = 160;
  s.height = 90;
  EXPECT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(why, "min-width");
  c.blockW = 16;
  c.blockH = 16;
  c.maxBlocks = 8160;
  s.width = 1920;
  s.height = 1080;
  EXPECT_TRUE(StreamFits(c, s));
  c.maxBlocks = 8000;
  EXPECT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(why, "block-count");
}

// The software HEVC encoder of the same device stops at 512 per side.
TEST(CodecCaps, StreamFitsSoftwareLimitStillApplies) {
  ProviderCaps c;
  c.minW = 2;
  c.minH = 2;
  c.maxW = 512;
  c.maxH = 512;
  c.widthAlign = 2;
  c.heightAlign = 2;
  StreamCaps s;
  s.width = 640;
  s.height = 360;
  EXPECT_FALSE(StreamFits(c, s));
  s.width = 512;
  s.height = 360;
  EXPECT_TRUE(StreamFits(c, s));
}

TEST(CodecCaps, StreamFitsProfileAndBitDepth) {
  ProviderCaps c;
  c.maxBitDepth = 8;
  c.profiles = {66, 77};
  StreamCaps s;
  s.width = 640;
  s.height = 360;
  s.profile = 100;
  EXPECT_FALSE(StreamFits(c, s));
  s.profile = 66;
  s.bitDepth = 10;
  EXPECT_FALSE(StreamFits(c, s));
  s.bitDepth = 8;
  EXPECT_TRUE(StreamFits(c, s));
}

// Decoder profiles (MediaCodecInfo numbering) -> the 10-bit 4:2:0 depth.
TEST(CodecCaps, ProfilesGiveBitDepth) {
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {}), 8);
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {0x01, 0x04}), 8);         // Main, MainStill
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {0x01, 0x02}), 10);        // + Main10
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {0x01, 0x1000}), 10);      // Main10 HDR10
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {0x01, 0x2000}), 10);      // Main10 HDR10+
  EXPECT_EQ(MaxBitDepthForProfiles("h264", {0x01, 0x02, 0x08}), 8);   // Baseline .. High
  EXPECT_EQ(MaxBitDepthForProfiles("h264", {0x08, 0x10}), 10);        // High10
  EXPECT_EQ(MaxBitDepthForProfiles("vp9", {0x01}), 8);
  EXPECT_EQ(MaxBitDepthForProfiles("vp9", {0x01, 0x04}), 10);         // Profile 2
  EXPECT_EQ(MaxBitDepthForProfiles("vp9", {0x01, 0x02, 0x08}), 8);    // 4:2:2 / 4:4:4 only
  // AVC High10 = 0x10 is a HEVC/VP9 number with another meaning: per codec.
  EXPECT_EQ(MaxBitDepthForProfiles("hevc", {0x10}), 8);
}

// The GPU input path takes the profile depth; CPU / display keep maxBitDepth.
TEST(CodecCaps, GpuInputUsesProfileBitDepth) {
  ProviderCaps c;
  c.maxBitDepth = 8;
  c.maxBitDepthGpu = 10;
  StreamCaps s;
  s.width = 640;
  s.height = 360;
  s.bitDepth = 10;
  EXPECT_FALSE(StreamFits(c, s));
  s.gpuInput = true;
  EXPECT_TRUE(StreamFits(c, s));
  c.maxBitDepthGpu = 0;  // not set: maxBitDepth
  EXPECT_FALSE(StreamFits(c, s));
  c.maxBitDepth = 10;
  EXPECT_TRUE(StreamFits(c, s));
}

TEST(CodecCaps, SwDecodeBoundedByCores) {
  EXPECT_GE(SwDecodeThreadCap(), 1);
  EXPECT_GE(FfmpegThreadCount(), 1);
  EXPECT_LE(FfmpegThreadCount(), 4);
}

TEST(CodecCaps, DescribeStreamMisfitNamesTheLimitWithNumbers) {
  ProviderCaps c;
  c.minW = 176;
  c.minH = 144;
  c.maxW = 512;
  c.maxH = 512;
  c.widthAlign = 16;
  c.heightAlign = 16;
  c.blockW = 16;
  c.blockH = 16;
  c.maxBlocks = 1024;
  StreamCaps s;
  s.width = 640;
  s.height = 360;
  std::string why;
  ASSERT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(DescribeStreamMisfit(c, s, why), "max-width 640>512");
  s.width = 500;
  s.height = 513;  // padded to 528
  ASSERT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(DescribeStreamMisfit(c, s, why), "max-height 528>512");
  s.width = 100;
  s.height = 300;
  ASSERT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(DescribeStreamMisfit(c, s, why), "min-width 100<176");
  c.minW = 0;
  c.minH = 0;
  c.maxW = 4096;
  c.maxH = 4096;
  s.width = 512;
  s.height = 512;
  c.maxBlocks = 1000;  // 32 x 32 = 1024 blocks
  ASSERT_FALSE(StreamFits(c, s, &why));
  EXPECT_EQ(DescribeStreamMisfit(c, s, why), "block-count 1024>1000");
}
