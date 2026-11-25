// The per-draw colour stage: identity for SDR on SDR, gamut conversion,
// BT.2408 graphics white on HDR output, HDR to HDR, and "unsupported" (never a
// silent identity) for what E25 adds later. Also the parity output colour of
// an export (the source's description, as the CPU path writes it).

#include "compose/ColorStage.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

SourceColor Video(int primaries, int transfer) {
  SourceColor s;
  s.primaries = primaries;
  s.transfer = transfer;
  return s;
}

OutputColor Out(int primaries, int transfer, int bits = 8) {
  OutputColor o;
  o.primaries = primaries;
  o.transfer = transfer;
  o.bitDepth = bits;
  return o;
}

ColorStageDesc Stage(const SourceColor& s, const OutputColor& o, ColorOps ops = {}) {
  ColorStageDesc d;
  const Status st = BuildColorStage(s, o, ops, &d);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return d;
}

}  // namespace

TEST(ComposeColorStage, TransferFamilies) {
  for (int t : {1, 2, 6, 7, 13, 14, 15}) {
    EXPECT_EQ(FamilyOfTransfer(t), TransferFamily::Sdr) << t;
  }
  EXPECT_EQ(FamilyOfTransfer(16), TransferFamily::Pq);
  EXPECT_EQ(FamilyOfTransfer(18), TransferFamily::Hlg);
  EXPECT_EQ(FamilyOfTransfer(8), TransferFamily::Linear);
  EXPECT_EQ(FamilyOfTransfer(4), TransferFamily::Unsupported);
  EXPECT_EQ(FamilyOfTransfer(17), TransferFamily::Unsupported);
}

TEST(ComposeColorStage, SdrOnSdrOfOneGamutIsTheIdentity) {
  const OutputColor out709 = Out(1, 1);
  EXPECT_TRUE(Stage(Video(1, 1), out709).identity);
  EXPECT_TRUE(Stage(Video(6, 6), out709).identity) << "BT.601 video on BT.709";
  EXPECT_TRUE(Stage(ImageSourceColor(), out709).identity) << "sRGB image on BT.709";
  EXPECT_TRUE(Stage(Video(9, 14), Out(9, 1)).identity) << "8-bit BT.2020 SDR";
  const ColorStageDesc d = Stage(Video(1, 1), out709);
  const Vec3 v = EvaluateColorStage(d, {0.2, 0.5, 0.9});
  EXPECT_DOUBLE_EQ(v[0], 0.2);
  EXPECT_DOUBLE_EQ(v[1], 0.5);
  EXPECT_DOUBLE_EQ(v[2], 0.9);
}

TEST(ComposeColorStage, SdrImageOnBt2020OutputConvertsTheGamut) {
  const ColorStageDesc d = Stage(ImageSourceColor(), Out(9, 1));
  ASSERT_FALSE(d.identity);
  EXPECT_FALSE(d.gamutIdentity());
  Mat3 m;
  ASSERT_TRUE(GamutMatrix(1, 9, &m));
  for (int i = 0; i < 9; ++i) {
    EXPECT_NEAR(d.gamut.m[i], m[i], 1e-12);
  }
  // White and black are kept; the SDR curve is the same on both sides, so
  // only the gamut changes: red = sRGB(0.6274 linear) in the first channel.
  const Vec3 white = EvaluateColorStage(d, {1, 1, 1});
  const Vec3 black = EvaluateColorStage(d, {0, 0, 0});
  for (int c = 0; c < 3; ++c) {
    EXPECT_NEAR(white[c], 1.0, 1e-9);
    EXPECT_NEAR(black[c], 0.0, 1e-9);
  }
  const Vec3 red = EvaluateColorStage(d, {1, 0, 0});
  EXPECT_NEAR(red[0], SrgbInverseEotf(m[0]), 1e-9);
  EXPECT_NEAR(red[1], SrgbInverseEotf(m[3]), 1e-9);
}

TEST(ComposeColorStage, SdrGraphicsOnHdrOutputSitAtBt2408White) {
  // BT.2408: 100 % SDR graphics white = 203 cd/m2 = PQ 58 %, HLG 75 %.
  const Vec3 pq = EvaluateColorStage(Stage(ImageSourceColor(), Out(9, 16, 10)), {1, 1, 1});
  EXPECT_NEAR(pq[0], PqInverseEotf(203.0), 1e-9);
  EXPECT_NEAR(pq[0], 0.58, 0.005);
  const Vec3 hlg = EvaluateColorStage(Stage(ImageSourceColor(), Out(9, 18, 10)), {1, 1, 1});
  EXPECT_NEAR(hlg[1], 0.75, 0.002);
  // SDR video (BT.1886 display light) lands on the same white.
  const Vec3 video = EvaluateColorStage(Stage(Video(1, 1), Out(9, 16, 10)), {1, 1, 1});
  EXPECT_NEAR(video[2], PqInverseEotf(203.0), 1e-9);
  // Black stays black (PQ encodes 0 cd/m2 as a signal of 7e-7).
  const Vec3 black = EvaluateColorStage(Stage(ImageSourceColor(), Out(9, 16, 10)), {0, 0, 0});
  EXPECT_NEAR(black[0], 0.0, 1e-5);
  // Mid grey: BT.1886 of 0.5 = 0.189 -> 38.5 cd/m2.
  const Vec3 mid = EvaluateColorStage(Stage(Video(1, 1), Out(9, 16, 10)), {0.5, 0.5, 0.5});
  EXPECT_NEAR(mid[0], PqInverseEotf(203.0 * Bt1886Eotf(0.5)), 1e-9);
}

TEST(ComposeColorStage, HdrToHdr) {
  EXPECT_TRUE(Stage(Video(9, 16), Out(9, 16, 10)).identity);
  EXPECT_TRUE(Stage(Video(9, 18), Out(9, 18, 10)).identity);
  // PQ reference white -> HLG reference white.
  const ColorStageDesc d = Stage(Video(9, 16), Out(9, 18, 10));
  EXPECT_FALSE(d.identity);
  const double pqWhite = PqInverseEotf(203.0);
  const Vec3 v = EvaluateColorStage(d, {pqWhite, pqWhite, pqWhite});
  EXPECT_NEAR(v[0], 0.75, 0.002);
}

TEST(ComposeColorStage, UnsupportedInputsFailInsteadOfAnIdentity) {
  ColorStageDesc d;
  // Transfers outside SDR / PQ / HLG / linear, unknown primaries, a linear or
  // unknown output, an Apple Log LUT on a source that is not Apple Log.
  EXPECT_FALSE(BuildColorStage(Video(1, 4), Out(1, 1), {}, &d).ok);
  EXPECT_FALSE(BuildColorStage(Video(22, 1), Out(1, 1), {}, &d).ok);
  EXPECT_FALSE(BuildColorStage(Video(1, 1), Out(1, 17), {}, &d).ok);
  EXPECT_FALSE(BuildColorStage(Video(1, 1), Out(1, 8), {}, &d).ok);
  ColorOps lut;
  lut.lut.enabled = true;
  EXPECT_FALSE(BuildColorStage(Video(1, 1), Out(1, 1), lut, &d).ok) << "a LUT without entries";
  lut.lut.size3d = 2;
  lut.lut.inputSpace = LutInputSpace::AppleLog;
  EXPECT_FALSE(BuildColorStage(Video(9, 18), Out(1, 1), lut, &d).ok);
  // E25 (P9): HDR to SDR, Log and LUTs build their stages now.
  EXPECT_TRUE(BuildColorStage(Video(9, 16), Out(1, 1), {}, &d).ok);
  EXPECT_TRUE(d.toneMap);
  EXPECT_TRUE(BuildColorStage(Video(9, 18), Out(1, 1), {}, &d).ok);
  SourceColor appleLog = Video(9, 1);
  appleLog.log = LogCurve::AppleLog;
  EXPECT_TRUE(BuildColorStage(appleLog, Out(1, 1), {}, &d).ok);
  EXPECT_EQ(d.decode, Curve::AppleLog);
}

TEST(ComposeColorStage, GraphicsColoursEncodeForTheOutput) {
  Vec3 c;
  ASSERT_TRUE(EncodeGraphicsColor({0, 0, 0}, Out(1, 1), &c).ok);
  EXPECT_DOUBLE_EQ(c[0], 0.0);
  ASSERT_TRUE(EncodeGraphicsColor({1, 0.5, 0.25}, Out(1, 1), &c).ok);
  EXPECT_DOUBLE_EQ(c[1], 0.5);
  ASSERT_TRUE(EncodeGraphicsColor({0, 0, 0}, Out(9, 16, 10), &c).ok);
  EXPECT_NEAR(c[2], 0.0, 1e-5);
  ASSERT_TRUE(EncodeGraphicsColor({1, 1, 1}, Out(9, 18, 10), &c).ok);
  EXPECT_NEAR(c[0], 0.75, 0.002);
}

TEST(ComposeColorStage, ImageSourceIsSrgbGraphics) {
  const SourceColor s = ImageSourceColor();
  EXPECT_EQ(s.primaries, 1);
  EXPECT_EQ(s.transfer, 13);
  EXPECT_EQ(s.range, ColorRange::Full);
  EXPECT_TRUE(s.graphics);
}

TEST(ComposeColorStage, ExportOutputKeepsTheSourceDescription) {
  // Tagged BT.709 1080p, decoded in limited range.
  VideoTrackInfo t;
  t.codedWidth = 1920;
  t.codedHeight = 1080;
  t.matrix = ColorMatrix::Bt709;
  t.color = {1, 1, 1, 1};
  OutputColor o = OutputColorForExport(t, ColorRange::Limited, true);
  EXPECT_EQ(o.tag, ExportColorDescription(t, ColorRange::Limited, true));
  EXPECT_EQ(o.matrix, 1);
  EXPECT_EQ(o.range, ColorRange::Limited);
  EXPECT_EQ(o.bitDepth, 8);
  SourceColor s = SourceColorForTrack(t, ColorRange::Limited);
  EXPECT_EQ(s.matrix, 1);
  EXPECT_TRUE(Stage(s, o).identity);

  // Untagged SD clip: the pipeline infers BT.601; the file stays untagged.
  VideoTrackInfo sd;
  sd.codedWidth = 640;
  sd.codedHeight = 480;
  sd.matrix = ColorMatrix::Bt601;
  o = OutputColorForExport(sd, ColorRange::Full, true);
  EXPECT_FALSE(o.tag.any());
  EXPECT_EQ(o.matrix, 6);
  EXPECT_EQ(o.range, ColorRange::Full);
  s = SourceColorForTrack(sd, ColorRange::Full);
  EXPECT_EQ(s.range, ColorRange::Full);
  EXPECT_TRUE(Stage(s, o).identity);

  // 10-bit PQ narrowed to 8 bits keeps its curve: still PQ, still identity.
  VideoTrackInfo hdr;
  hdr.codedWidth = 3840;
  hdr.codedHeight = 2160;
  hdr.bitDepth = 10;
  hdr.matrix = ColorMatrix::Bt2020;
  hdr.color = {9, 16, 9, 1};
  o = OutputColorForExport(hdr, ColorRange::Limited, true);
  EXPECT_EQ(o.transfer, 16);
  EXPECT_EQ(o.primaries, 9);
  EXPECT_EQ(o.matrix, 9);
  EXPECT_TRUE(Stage(SourceColorForTrack(hdr, ColorRange::Limited), o).identity);
  // A decoder that does not keep the curve: the tag drops the transfer, the
  // pixels are unchanged, so the stage stays the identity.
  o = OutputColorForExport(hdr, ColorRange::Limited, false);
  EXPECT_EQ(o.tag.transfer, 2);
  EXPECT_TRUE(Stage(SourceColorForTrack(hdr, ColorRange::Limited), o).identity);
}
