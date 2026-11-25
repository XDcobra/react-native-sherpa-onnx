// E25 colour: Apple Log, the BT.2390 EETF and its inverse, the max-RGB tone
// map, gamut mapping (BT.709 colours kept), the `.cube` parser, the colour stage with tone
// mapping, Log and LUTs, the output of `dynamicRange`, and the detection
// fields. Reference values come from the ITU documents (BT.2100, BT.2408), an
// independent Python reading of BT.2390 section 5.4.1, and the colour-science
// library 0.4.7 (Apple Log, BT.2100 HLG, the BT.2020 -> BT.709 matrix).

#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "compose/ColorStage.h"
#include "compose/CompositionSpec.h"
#include "compose/CubeLut.h"
#include "compose/SceneBuilder.h"
#include "core/Timeline.h"
#include "encode/ExportPlan.h"
#include "preview/PreviewDynamicRange.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

SourceColor Video(int primaries, int transfer, double peak = 0) {
  SourceColor s;
  s.primaries = primaries;
  s.transfer = transfer;
  s.matrix = primaries == 9 ? 9 : 1;
  s.peakNits = peak;
  return s;
}

OutputColor Out(int primaries, int transfer, int bits = 8) {
  OutputColor o;
  o.primaries = primaries;
  o.transfer = transfer;
  o.bitDepth = bits;
  return o;
}

ColorStageDesc Stage(const SourceColor& s, const OutputColor& o, const ColorOps& ops = {}) {
  ColorStageDesc d;
  const Status st = BuildColorStage(s, o, ops, &d);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return d;
}

Vec3 Grey(double v) { return {v, v, v}; }

/** SDR BT.1886 signal of display light `nits` with white at 203 cd/m2. */
double SdrOf(double nits) { return std::pow(nits / 203.0, 1.0 / 2.4); }

/** An N^3 LUT of `f` (red fastest). */
std::vector<float> MakeLut3(int n, Vec3 (*f)(const Vec3&)) {
  std::vector<float> d;
  for (int b = 0; b < n; ++b)
    for (int g = 0; g < n; ++g)
      for (int r = 0; r < n; ++r) {
        const Vec3 v = f({r / (n - 1.0), g / (n - 1.0), b / (n - 1.0)});
        d.push_back(static_cast<float>(v[0]));
        d.push_back(static_cast<float>(v[1]));
        d.push_back(static_cast<float>(v[2]));
      }
  return d;
}

Vec3 IdentityF(const Vec3& v) { return v; }
Vec3 SwapF(const Vec3& v) { return {v[1], v[2], v[0]}; }
Vec3 WarmF(const Vec3& v) { return {0.9 * v[0] + 0.1, v[1], 0.8 * v[2]}; }

ColorOps LutOps(const std::vector<float>& data, int n, LutInputSpace space, double strength = 1) {
  ColorOps ops;
  ops.lut.enabled = true;
  ops.lut.size3d = n;
  ops.lut.texture3d = 1;
  ops.lut.data3d = data.data();
  ops.lut.inputSpace = space;
  ops.lut.strength = strength;
  return ops;
}

}  // namespace

// --- Curves and operators ------------------------------------------------------------

TEST(ComposeE25Math, AppleLogMatchesTheWhitePaperCurve) {
  // colour-science 0.4.7 log_encoding_AppleLogProfile.
  const double r[] = {0.0, 0.005, 0.01, 0.18, 1.0, 4.0, 12.0};
  const double p[] = {0.15047645230091253, 0.1783337063187773, 0.20855531870307897,
                      0.4882724585268676,  0.6945529830551911, 0.8646759795175297,
                      0.9999999784008755};
  for (int i = 0; i < 7; ++i) {
    EXPECT_NEAR(AppleLogEncode(r[i]), p[i], 1e-12) << r[i];
    EXPECT_NEAR(AppleLogDecode(p[i]), r[i], 1e-9) << p[i];
  }
  EXPECT_NEAR(AppleLogDecode(0.48827245852686763), 0.18, 1e-12);
  EXPECT_DOUBLE_EQ(AppleLogEncode(-1.0), 0.0) << "below R0";
  // Continuous at Rt (both pieces meet).
  EXPECT_NEAR(AppleLogEncode(0.01 - 1e-9), AppleLogEncode(0.01), 1e-7);
}

TEST(ComposeE25Math, AppleLogRendersMidGreyAndWhiteWhereBt2408PutsThem) {
  EXPECT_NEAR(HlgReferenceSceneWhite(), 0.26496255978640015, 1e-12);
  // Diffuse white at HLG 75 % = 203 cd/m2; 18 % grey at 26 cd/m2 (HLG 38 %).
  EXPECT_NEAR(AppleLogToDisplayNits(Grey(AppleLogEncode(1.0)), 1000)[0], 203.15, 0.01);
  EXPECT_NEAR(AppleLogToDisplayNits(Grey(AppleLogEncode(0.18)), 1000)[0], 25.95, 0.01);
  // The top of the curve (reflectance 12) about 4000 cd/m2.
  EXPECT_NEAR(AppleLogToDisplayNits(Grey(1.0), 1000)[0], 4000, 25);
}

TEST(ComposeE25Math, HlgEotfOfAColourMatchesColourScience) {
  const Vec3 v = HlgEotf({0.9, 0.4, 0.2}, 1000);
  // colour-science derives b, c from a in full precision; BT.2100 prints 8 digits.
  EXPECT_NEAR(v[0], 417.3118760947538, 1e-5);
  EXPECT_NEAR(v[1], 38.252312565309644, 1e-5);
  EXPECT_NEAR(v[2], 9.563078141327411, 1e-5);
}

TEST(ComposeE25Math, Bt2020To709MatrixMatchesColourScience) {
  Mat3 m;
  ASSERT_TRUE(GamutMatrix(9, 1, &m));
  const double want[9] = {1.6604910021084338,   -0.5876411387885501, -0.0728498633198848,
                          -0.12455047452159058, 1.1328998971259605,  -0.008349422604369461,
                          -0.018150763354905217, -0.10057889800800743, 1.1187296613629123};
  for (int i = 0; i < 9; ++i) EXPECT_NEAR(m[i], want[i], 1e-6) << i;
}

TEST(ComposeE25Math, Bt2390EetfMatchesAnIndependentReading) {
  // BT.2390-10 5.4.1 in Python (target black 0): 1000 -> 203 and 4000 -> 1000.
  EetfParams sdr;
  sdr.sourcePeakNits = 1000;
  sdr.targetPeakNits = 203;
  const double in[] = {26, 100, 203, 500, 1000};
  const double out[] = {25.99999999999977, 99.36109054986098, 159.04186545948025,
                        198.85600894863137, 203.0};
  for (int i = 0; i < 5; ++i) {
    EXPECT_NEAR(PqEotf(Bt2390Eetf(PqInverseEotf(in[i]), sdr)), out[i], 1e-6) << in[i];
  }
  EetfParams hlg;
  hlg.sourcePeakNits = 4000;
  hlg.targetPeakNits = 1000;
  EXPECT_NEAR(PqEotf(Bt2390Eetf(PqInverseEotf(203), hlg)), 203.0, 1e-6);
  EXPECT_NEAR(PqEotf(Bt2390Eetf(PqInverseEotf(1000), hlg)), 814.6125156839508, 1e-6);
  EXPECT_NEAR(PqEotf(Bt2390Eetf(PqInverseEotf(2000), hlg)), 974.9371738732646, 1e-6);
  EXPECT_NEAR(PqEotf(Bt2390Eetf(PqInverseEotf(4000), hlg)), 1000.0, 1e-6);
}

TEST(ComposeE25Math, Bt2390InverseUndoesTheEetf) {
  EetfParams p;
  p.sourcePeakNits = 1000;
  p.targetPeakNits = 203;
  for (double nits = 0.01; nits < 1000; nits *= 1.37) {
    const double e = PqInverseEotf(nits);
    EXPECT_NEAR(Bt2390EetfInverse(Bt2390Eetf(e, p), p), e, 2e-7) << nits;
  }
  EXPECT_NEAR(Bt2390EetfInverse(PqInverseEotf(203), p), PqInverseEotf(1000), 1e-9)
      << "the target peak lifts to the source peak";
}

TEST(ComposeE25Math, ToneMapMaxRgbKeepsHueAndPassesBelowTheKnee) {
  EetfParams p;
  p.sourcePeakNits = 1000;
  p.targetPeakNits = 203;
  // Below the knee (about 95 cd/m2 here) nothing changes.
  const Vec3 low = ToneMapMaxRgb({50, 20, 5}, p);
  EXPECT_NEAR(low[0], 50, 1e-9);
  EXPECT_NEAR(low[1], 20, 1e-9);
  // A highlight is scaled as a whole: the channel ratios stay.
  const Vec3 hi = ToneMapMaxRgb({800, 400, 100}, p);
  EXPECT_LT(hi[0], 203.0 + 1e-9);
  EXPECT_NEAR(hi[1] / hi[0], 0.5, 1e-12);
  EXPECT_NEAR(hi[2] / hi[0], 0.125, 1e-12);
  EXPECT_NEAR(hi[0], PqEotf(Bt2390Eetf(PqInverseEotf(800), p)), 1e-9);
  // The source peak lands on the target peak, and the inverse lifts it back.
  EXPECT_NEAR(ToneMapMaxRgb(Grey(1000), p)[0], 203, 1e-6);
  const Vec3 back = InverseToneMapMaxRgb(hi, p);
  EXPECT_NEAR(back[0], 800, 1e-3);
  EXPECT_NEAR(back[2], 100, 1e-3);
}

TEST(ComposeE25Math, GamutCompressionKeepsLuminanceAndStaysInside) {
  const LumaCoeffs l709 = LumaOfPrimaries(1);
  EXPECT_NEAR(l709.kr, 0.2126, 1e-4);
  EXPECT_NEAR(l709.kb, 0.0722, 1e-4);
  Mat3 m;
  ASSERT_TRUE(GamutMatrix(9, 1, &m));
  // Colours well inside pass unchanged.
  const Vec3 in = {0.5, 0.4, 0.3};
  const Vec3 same = CompressToGamut(in, l709);
  for (int c = 0; c < 3; ++c) EXPECT_DOUBLE_EQ(same[c], in[c]);
  // BT.2020 primaries land inside BT.709 with their luminance.
  for (const Vec3& p : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}, Vec3{1, 0.45, 0}}) {
    const Vec3 lin = Multiply(m, p);
    const Vec3 c = CompressToGamut(lin, l709);
    const double y0 = l709.kr * lin[0] + l709.kg() * lin[1] + l709.kb * lin[2];
    const double y1 = l709.kr * c[0] + l709.kg() * c[1] + l709.kb * c[2];
    EXPECT_NEAR(y1, y0, 1e-12);
    for (int k = 0; k < 3; ++k) EXPECT_GE(c[k], 0.0);
  }
  // Monotonic in saturation: more saturated in, more saturated out.
  double last = 0;
  for (double s = 0.0; s <= 3.0; s += 0.05) {
    const Vec3 v = {1.0 + s, 1.0, 1.0 - s};
    const Vec3 c = CompressToGamut(v, l709);
    EXPECT_GE(c[0] - c[2], last - 1e-12) << s;
    last = c[0] - c[2];
  }
}

// --- .cube ---------------------------------------------------------------------------

TEST(ComposeE25Cube, ParsesAdobeAndResolveForms) {
  CubeLut lut;
  const std::string three =
      "\xEF\xBB\xBF# comment\r\nTITLE \"Look one\"\r\nLUT_3D_SIZE 2\r\n"
      "DOMAIN_MIN 0 0 0\r\nDOMAIN_MAX 1 1 1\r\n"
      "0 0 0\r\n1 0 0\r\n0 1 0\r\n1 1 0\r\n0 0 1\r\n1 0 1\r\n0 1 1\r\n1 1 1\r\n";
  ASSERT_TRUE(ParseCubeLut(three, &lut).ok);
  EXPECT_EQ(lut.title, "Look one");
  EXPECT_EQ(lut.size3d, 2);
  EXPECT_EQ(lut.data3d.size(), 24u);
  EXPECT_FLOAT_EQ(lut.data3d[3], 1.0f) << "red fastest";
  const auto v = ApplyCubeLut(lut, {0.25, 0.5, 0.75});
  EXPECT_NEAR(v[0], 0.25, 1e-6);
  EXPECT_NEAR(v[2], 0.75, 1e-6);

  const std::string one = "LUT_1D_SIZE 3\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n"
                          "0 0 0\n0.25 0.5 1e-1\n1.0 1 1.\n";
  ASSERT_TRUE(ParseCubeLut(one, &lut).ok);
  EXPECT_EQ(lut.size1d, 3);
  EXPECT_DOUBLE_EQ(lut.domain1dMax[0], 2.0);
  const auto w = ApplyCubeLut(lut, {1.0, 1.0, 1.0});  // the middle entry
  EXPECT_NEAR(w[0], 0.25, 1e-7);
  EXPECT_NEAR(w[2], 0.1, 1e-7);

  // Resolve: a 1D shaper and a 3D LUT with their own input ranges.
  std::string both = "LUT_1D_SIZE 2\nLUT_1D_INPUT_RANGE 0 4\nLUT_3D_SIZE 2\n"
                     "LUT_3D_INPUT_RANGE 0 1\n0 0 0\n1 1 1\n";
  for (int i = 0; i < 8; ++i) both += "0.5 0.5 0.5\n";
  ASSERT_TRUE(ParseCubeLut(both, &lut).ok);
  EXPECT_EQ(lut.size1d, 2);
  EXPECT_EQ(lut.size3d, 2);
  EXPECT_DOUBLE_EQ(lut.domain1dMax[1], 4.0);
  EXPECT_DOUBLE_EQ(lut.domain3dMax[1], 1.0);
  EXPECT_NEAR(ApplyCubeLut(lut, {2, 2, 2})[0], 0.5, 1e-7);
}

TEST(ComposeE25Cube, RejectsMalformedFiles) {
  CubeLut lut;
  auto bad = [&](const std::string& text, const std::string& what) {
    const Status st = ParseCubeLut(text, &lut);
    EXPECT_FALSE(st.ok) << what;
    EXPECT_EQ(st.errorCode, kErrInvalidArgument) << what;
    return st.errorMessage;
  };
  std::string eight;
  for (int i = 0; i < 8; ++i) eight += "0 0 0\n";
  bad("", "empty");
  bad("LUT_3D_SIZE 2\n" + eight + "0 0 0\n", "too many entries");
  bad("LUT_3D_SIZE 2\n0 0 0\n", "too few entries");
  bad("LUT_3D_SIZE 66\n", "3D size above 65");
  bad("LUT_3D_SIZE 1\n0 0 0\n", "3D size 1");
  bad("LUT_1D_SIZE 70000\n", "1D size above 65536");
  bad("LUT_3D_SIZE 2\nFOO 1\n" + eight, "unknown keyword");
  bad("LUT_3D_SIZE 2\n0,5 0 0\n" + eight.substr(6), "decimal comma");
  bad("LUT_3D_SIZE 2\n0 0\n" + eight.substr(6), "two numbers");
  bad("LUT_3D_SIZE 2\nnan 0 0\n" + eight.substr(6), "nan");
  bad("LUT_3D_SIZE 2\n1e999 0 0\n" + eight.substr(6), "infinite");
  bad("LUT_3D_SIZE 2\n0 0 0\nDOMAIN_MAX 1 1 1\n" + eight.substr(6), "keyword after data");
  bad("LUT_3D_SIZE 2\nDOMAIN_MIN 1 0 0\nDOMAIN_MAX 1 1 1\n" + eight, "max not above min");
  bad("0 0 0\n", "data before the size");
  const std::string msg = bad("LUT_3D_SIZE 2\n\n0 x 0\n", "names the line");
  EXPECT_NE(msg.find("line 3"), std::string::npos) << msg;
  EXPECT_FALSE(LoadCubeLutFile("/nonexistent/x.cube", &lut).ok);
}

// --- The colour stage ------------------------------------------------------------------

TEST(ComposeE25Stage, PqToSdrToneMapsWithTheEetf) {
  const ColorStageDesc d = Stage(Video(9, 16), Out(1, 1));
  EXPECT_TRUE(d.toneMap);
  EXPECT_DOUBLE_EQ(d.eetf.sourcePeakNits, 1000) << "no metadata: 1000 cd/m2";
  EXPECT_DOUBLE_EQ(d.eetf.targetPeakNits, 203);
  EXPECT_EQ(d.gamut.mode, GamutMode::Compress);
  // Greys: 26 cd/m2 passes, 203 cd/m2 rolls off to 159, 1000 cd/m2 is SDR white.
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(26)))[1], SdrOf(26), 1e-6);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(203)))[1], SdrOf(159.04186545948025), 1e-6);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(1000)))[1], 1.0, 1e-6);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(4000)))[1], 1.0, 1e-9) << "clipped";
  // MaxCLL 4000: 1000 cd/m2 is no longer white.
  const ColorStageDesc d4 = Stage(Video(9, 16, 4000), Out(1, 1));
  EXPECT_DOUBLE_EQ(d4.eetf.sourcePeakNits, 4000);
  EXPECT_LT(EvaluateColorStage(d4, Grey(PqInverseEotf(1000)))[1], 0.99);
  EXPECT_NEAR(EvaluateColorStage(d4, Grey(PqInverseEotf(4000)))[1], 1.0, 1e-6);
}

TEST(ComposeE25Stage, HlgToSdrUsesTheOotfThenTheEetf) {
  const ColorStageDesc d = Stage(Video(9, 18), Out(1, 1));
  EXPECT_TRUE(d.toneMap);
  EXPECT_DOUBLE_EQ(d.eetf.sourcePeakNits, 1000);
  // HLG 75 % = 203 cd/m2 at 1000 cd/m2, then as PQ 203 above.
  EXPECT_NEAR(EvaluateColorStage(d, Grey(0.75))[0], SdrOf(159.04186545948025), 2e-4);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(1.0))[0], 1.0, 1e-6);
  // A BT.2020 primary comes out a valid BT.709 colour of its hue: moved
  // towards grey to the gamut edge (its green at 0), not clipped per channel.
  const Vec3 red = EvaluateColorStage(d, {0.75, 0, 0});
  EXPECT_GT(red[0], red[1]);
  EXPECT_GT(red[0], red[2]);
  EXPECT_NEAR(red[1], 0.0, 1e-9);
  EXPECT_GT(red[2], 0.0) << "blue lifted with the move towards grey";
}

TEST(ComposeE25Stage, AppleLogToSdrAndHdr) {
  SourceColor al = Video(9, 1);
  al.log = LogCurve::AppleLog;
  const ColorStageDesc d = Stage(al, Out(1, 1));
  EXPECT_EQ(d.decode, Curve::AppleLog);
  EXPECT_TRUE(d.toneMap);
  EXPECT_NEAR(d.eetf.sourcePeakNits, 4000, 25);
  // 18 % grey -> 26 cd/m2 -> SDR, below the knee.
  EXPECT_NEAR(EvaluateColorStage(d, Grey(AppleLogEncode(0.18)))[1], SdrOf(25.95), 2e-3);
  // To HLG 1000: diffuse white close to HLG reference white (the 4000 -> 1000 EETF passes 203).
  const ColorStageDesc h = Stage(al, Out(9, 18, 10));
  EXPECT_TRUE(h.toneMap);
  EXPECT_NEAR(EvaluateColorStage(h, Grey(AppleLogEncode(1.0)))[0], 0.75, 2e-3);
  EXPECT_TRUE(IsHdrSource(al));
}

TEST(ComposeE25Stage, KeepHdrConversions) {
  // PQ 4000 -> HLG: tone mapped to 1000; reference white stays.
  const ColorStageDesc d = Stage(Video(9, 16, 4000), Out(9, 18, 10));
  EXPECT_TRUE(d.toneMap);
  EXPECT_DOUBLE_EQ(d.eetf.targetPeakNits, 1000);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(203)))[0], 0.75, 1e-3);
  EXPECT_NEAR(EvaluateColorStage(d, Grey(PqInverseEotf(4000)))[0], 1.0, 1e-6);
  // PQ 1000 -> HLG 1000: no tone map. HLG -> PQ: no tone map, 75 % -> PQ 58 %.
  EXPECT_FALSE(Stage(Video(9, 16, 1000), Out(9, 18, 10)).toneMap);
  const ColorStageDesc h = Stage(Video(9, 18), Out(9, 16, 10));
  EXPECT_FALSE(h.toneMap);
  EXPECT_NEAR(EvaluateColorStage(h, Grey(0.75))[0], PqInverseEotf(203.152), 2e-4);
  // HLG on HLG and PQ on PQ stay identities (the keep-HDR export of an HDR clip).
  EXPECT_TRUE(Stage(Video(9, 18), Out(9, 18, 10)).identity);
  EXPECT_TRUE(Stage(Video(9, 16, 4000), Out(9, 16, 10)).identity);
}

TEST(ComposeE25Stage, Rec709LutOnSdrAndStrength) {
  const auto ident = MakeLut3(17, IdentityF);
  const auto warm = MakeLut3(17, WarmF);
  // Identity LUT on SDR = the identity.
  const ColorStageDesc i = Stage(Video(1, 1), Out(1, 1), LutOps(ident, 17, LutInputSpace::Rec709));
  EXPECT_FALSE(i.identity);
  for (const Vec3& v : {Vec3{0.1, 0.5, 0.9}, Vec3{1, 1, 1}, Vec3{0, 0, 0}}) {
    const Vec3 o = EvaluateColorStage(i, v);
    for (int c = 0; c < 3; ++c) EXPECT_NEAR(o[c], v[c], 1e-6);
  }
  // An affine LUT is exact (tetrahedral), at full and half strength.
  const ColorStageDesc w = Stage(Video(1, 1), Out(1, 1), LutOps(warm, 17, LutInputSpace::Rec709));
  const Vec3 o = EvaluateColorStage(w, {0.5, 0.5, 0.5});
  EXPECT_NEAR(o[0], 0.55, 1e-6);
  EXPECT_NEAR(o[2], 0.4, 1e-6);
  const ColorStageDesc half =
      Stage(Video(1, 1), Out(1, 1), LutOps(warm, 17, LutInputSpace::Rec709, 0.5));
  EXPECT_NEAR(EvaluateColorStage(half, {0.5, 0.5, 0.5})[0], 0.525, 1e-6);
  // Strength 0 on an HDR source = the tone-mapped picture without a LUT.
  const ColorStageDesc none = Stage(Video(9, 16), Out(1, 1));
  const ColorStageDesc zero =
      Stage(Video(9, 16), Out(1, 1), LutOps(warm, 17, LutInputSpace::Rec709, 0));
  for (double nits : {1.0, 26.0, 90.0}) {
    const Vec3 v = {PqInverseEotf(nits), PqInverseEotf(nits * 0.5), PqInverseEotf(nits * 0.1)};
    const Vec3 a = EvaluateColorStage(none, v);
    const Vec3 b = EvaluateColorStage(zero, v);
    for (int c = 0; c < 3; ++c) EXPECT_NEAR(a[c], b[c], 1e-6) << nits;
  }
}

TEST(ComposeE25Stage, Rec709LutOnKeepHdrIsLiftedBack) {
  const auto ident = MakeLut3(33, IdentityF);
  const ColorStageDesc d =
      Stage(Video(9, 16, 1000), Out(9, 16, 10), LutOps(ident, 33, LutInputSpace::Rec709));
  EXPECT_TRUE(d.toneMap709);
  EXPECT_TRUE(d.liftBack);
  // In-gamut greys and highlights come back to themselves.
  for (double nits : {5.0, 26.0, 100.0, 203.0, 600.0, 999.0}) {
    const double e = PqInverseEotf(nits);
    EXPECT_NEAR(EvaluateColorStage(d, Grey(e))[0], e, 5e-4) << nits;
  }
}

TEST(ComposeE25Stage, Rec709LutOnAHigherPeakSourceIsToneMappedToTheHlgPeak) {
  // An Apple Log clip (about 4000 cd/m2) with a Rec.709 LUT, kept as HLG 1000:
  // the LUT result is lifted back to the source peak, so it must be tone mapped
  // to the HLG peak again; without that the top of the range clips at 1000.
  SourceColor al = Video(9, 1);
  al.log = LogCurve::AppleLog;
  const auto ident = MakeLut3(33, IdentityF);
  const ColorStageDesc d = Stage(al, Out(9, 18, 10), LutOps(ident, 33, LutInputSpace::Rec709));
  ASSERT_TRUE(d.liftBack);
  EXPECT_TRUE(d.toneMap) << "lifted back above the HLG peak";
  EXPECT_DOUBLE_EQ(d.eetf.targetPeakNits, 1000);
  // A ramp over the whole stored range stays strictly rising to the top.
  double prev = -1;
  for (int i = 0; i <= 40; ++i) {
    const double code = 0.5 + 0.5 * i / 40.0;
    const double v = EvaluateColorStage(d, Grey(code))[1];
    EXPECT_GT(v, prev + 1e-5) << "code " << code << " clips";
    prev = v;
  }
  EXPECT_NEAR(prev, 1.0, 2e-3) << "the source peak lands on the HLG peak";
  // Without a tone map the clip case: an HLG-peak source needs none.
  const ColorStageDesc same =
      Stage(Video(9, 16, 1000), Out(9, 18, 10), LutOps(ident, 33, LutInputSpace::Rec709));
  EXPECT_FALSE(same.toneMap);
  // SDR output keeps the SDR render as the result.
  EXPECT_FALSE(Stage(al, Out(1, 1), LutOps(ident, 33, LutInputSpace::Rec709)).toneMap);
}

TEST(ComposeE25Stage, SignalLutReadsTheStoredCodes) {
  // A Samsung-Log-style clip tagged HLG: the override says "a log, its curve
  // unknown", the LUT reads the codes as stored (exact for an affine LUT).
  const auto swap = MakeLut3(9, SwapF);
  ColorOps ops = LutOps(swap, 9, LutInputSpace::Source);
  ops.override.transfer = h273::kTransferBt709;
  ops.override.log = LogCurve::Other;
  const ColorStageDesc d = Stage(Video(9, 18), Out(1, 1), ops);
  EXPECT_EQ(d.lutMode, LutMode::Signal);
  const Vec3 in = {0.2, 0.6, 0.35};
  const Vec3 o = EvaluateColorStage(d, in);
  EXPECT_NEAR(o[0], 0.6, 1e-6);
  EXPECT_NEAR(o[1], 0.35, 1e-6);
  EXPECT_NEAR(o[2], 0.2, 1e-6);
  // An Apple Log LUT needs an Apple Log source.
  ColorStageDesc x;
  EXPECT_FALSE(BuildColorStage(Video(9, 18), Out(1, 1), LutOps(swap, 9, LutInputSpace::AppleLog),
                               &x)
                   .ok);
  SourceColor al = Video(9, 1);
  al.log = LogCurve::AppleLog;
  const ColorStageDesc a = Stage(al, Out(1, 1), LutOps(swap, 9, LutInputSpace::AppleLog));
  EXPECT_NEAR(EvaluateColorStage(a, in)[2], 0.2, 1e-6);
}

TEST(ComposeE25Stage, LinearLutSeesLightAt203AsOne) {
  // A 1D LUT halving linear light over the domain 0..4 (1.0 = 203 cd/m2).
  std::vector<float> half;
  for (int i = 0; i < 5; ++i)
    for (int c = 0; c < 3; ++c) half.push_back(static_cast<float>(i * 0.5));
  ColorOps ops;
  ops.lut.enabled = true;
  ops.lut.size1d = 5;
  ops.lut.texture1d = 1;
  ops.lut.data1d = half.data();
  ops.lut.inputSpace = LutInputSpace::Linear;
  for (int c = 0; c < 3; ++c) ops.lut.domain1dMax[c] = 4.0;
  const ColorStageDesc d = Stage(Video(1, 1), Out(1, 1), ops);
  // SDR white (1.0 = 203 cd/m2) -> half the light.
  EXPECT_NEAR(EvaluateColorStage(d, Grey(1.0))[0], std::pow(0.5, 1 / 2.4), 1e-6);
}

TEST(ComposeE25Stage, OverridesAndDolbyVision) {
  // A Log clip tagged BT.709: the override makes it Apple Log (BT.2020).
  ColorOps ops;
  ops.override.transfer = h273::kTransferBt709;
  ops.override.log = LogCurve::AppleLog;
  const ColorStageDesc d = Stage(Video(1, 1), Out(1, 1), ops);
  EXPECT_EQ(d.decode, Curve::AppleLog);
  // A wrongly tagged PQ clip that is really HLG.
  ColorOps hlg;
  hlg.override.transfer = h273::kTransferHlg;
  EXPECT_EQ(Stage(Video(9, 16), Out(1, 1), hlg).decode, Curve::Hlg);
  // Dolby Vision 8.4 reads as its HLG base; profile 5 has no compatible base.
  VideoTrackInfo t;
  t.matrix = ColorMatrix::Bt2020;
  t.color.primaries = 9;
  t.color.transfer = 18;
  t.color.matrix = 9;
  t.dolbyVision.profile = 8;
  t.dolbyVision.compatibility = 4;
  EXPECT_EQ(Stage(SourceColorForTrack(t, ColorRange::Limited), Out(1, 1)).decode, Curve::Hlg);
  t.dolbyVision.profile = 5;
  t.dolbyVision.compatibility = 0;
  ColorStageDesc x;
  const Status st = BuildColorStage(SourceColorForTrack(t, ColorRange::Limited), Out(1, 1), {}, &x);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("profile 5"), std::string::npos);
}

TEST(ComposeE25Stage, TrackDetectionFeedsThePeakAndTheLogCurve) {
  VideoTrackInfo t;
  t.matrix = ColorMatrix::Bt2020;
  t.color.primaries = 9;
  t.color.transfer = 16;
  t.hdr.hasMastering = true;
  t.hdr.maxLuminance = 4000;
  EXPECT_DOUBLE_EQ(SourceColorForTrack(t, ColorRange::Limited).peakNits, 4000);
  t.hdr.hasContentLight = true;
  t.hdr.maxCll = 1500;
  EXPECT_DOUBLE_EQ(SourceColorForTrack(t, ColorRange::Limited).peakNits, 1500)
      << "the content's own peak when it is lower";
  t.log = StreamLogCurve::AppleLog;
  t.color.primaries = 2;
  const SourceColor al = SourceColorForTrack(t, ColorRange::Limited);
  EXPECT_EQ(al.log, LogCurve::AppleLog);
  EXPECT_EQ(al.primaries, 9);
  t.log = StreamLogCurve::AppleLog2;
  EXPECT_EQ(SourceColorForTrack(t, ColorRange::Limited).log, LogCurve::Other);
}

TEST(ComposeE25Output, DynamicRangeChoosesTheOutput) {
  VideoTrackInfo pq;
  pq.matrix = ColorMatrix::Bt2020;
  pq.color = {9, 16, 9, 1};
  pq.bitDepth = 10;
  VideoTrackInfo hlg = pq;
  hlg.color.transfer = 18;
  VideoTrackInfo sdr;
  sdr.matrix = ColorMatrix::Bt709;
  sdr.color = {1, 1, 1, 1};
  bool kept = true;
  // SDR (the default): an HDR clip becomes 8-bit BT.709.
  OutputColor o = OutputColorForRequest(pq, ColorRange::Limited, {}, &kept);
  EXPECT_FALSE(kept);
  EXPECT_EQ(o.transfer, 1);
  EXPECT_EQ(o.primaries, 1);
  EXPECT_EQ(o.matrix, 1);
  EXPECT_EQ(o.bitDepth, 8);
  EXPECT_EQ(o.tag.transfer, 1);
  EXPECT_EQ(o.tag.range, 1);
  // An SDR clip keeps today's parity output.
  o = OutputColorForRequest(sdr, ColorRange::Limited, {}, &kept);
  EXPECT_EQ(o.transfer, 1);
  EXPECT_EQ(o.tag.primaries, 1);
  // keep-HDR: the clip's own format, 10-bit BT.2020.
  OutputRequest keep;
  keep.range = DynamicRange::KeepHdr;
  o = OutputColorForRequest(pq, ColorRange::Limited, keep, &kept);
  EXPECT_TRUE(kept);
  EXPECT_EQ(o.transfer, 16);
  EXPECT_EQ(o.bitDepth, 10);
  EXPECT_EQ(o.matrix, 9);
  EXPECT_EQ(o.tag.transfer, 16);
  EXPECT_EQ(OutputColorForRequest(hlg, ColorRange::Limited, keep).transfer, 18);
  keep.format = HdrFormat::Pq;
  EXPECT_EQ(OutputColorForRequest(hlg, ColorRange::Limited, keep).transfer, 16);
  // An SDR clip has nothing to keep, unless a format is asked for.
  keep.format = HdrFormat::Auto;
  o = OutputColorForRequest(sdr, ColorRange::Limited, keep, &kept);
  EXPECT_FALSE(kept);
  EXPECT_EQ(o.bitDepth, 8);
  keep.format = HdrFormat::Hlg;
  o = OutputColorForRequest(sdr, ColorRange::Limited, keep, &kept);
  EXPECT_TRUE(kept);
  EXPECT_EQ(o.transfer, 18);
  // Apple Log keeps as HLG.
  VideoTrackInfo al = sdr;
  al.log = StreamLogCurve::AppleLog;
  keep.format = HdrFormat::Auto;
  EXPECT_EQ(OutputColorForRequest(al, ColorRange::Limited, keep).transfer, 18);
}

// --- The composition's colour: wire format and per-segment / per-layer looks ----


TEST(ComposeE25Spec, ParsesTheColourOfAComposition) {
  CompositionSpec spec;
  const std::string json = R"({"sources":[{"image":"/a.png"}],
    "colour":{"dynamicRange":"keepHdr","hdrFormat":"pq","dolbyVision":"regenerate",
              "luts":["/look.cube","/log.cube"],
              "pieces":[{"override":{"curve":"appleLog","primaries":9},
                         "lut":{"index":1,"strength":0.25,"inputSpace":"appleLog"}},null]},
    "layers":[{"source":1,"fromUs":0,"toUs":1000,"colour":{"lut":{"index":0}}}]})";
  const Status st = ParseCompositionJson(json, &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(spec.colour.request.range, DynamicRange::KeepHdr);
  EXPECT_EQ(spec.colour.request.format, HdrFormat::Pq);
  EXPECT_EQ(spec.colour.dolbyVision, DolbyVisionMode::Regenerate);
  ASSERT_EQ(spec.colour.luts.size(), 2u);
  ASSERT_EQ(spec.colour.pieces.size(), 2u);
  EXPECT_EQ(spec.colour.pieces[0].override.log, LogCurve::AppleLog);
  EXPECT_EQ(spec.colour.pieces[0].override.primaries, 9);
  EXPECT_EQ(spec.colour.pieces[0].lut, 1);
  EXPECT_DOUBLE_EQ(spec.colour.pieces[0].strength, 0.25);
  EXPECT_EQ(spec.colour.pieces[0].inputSpace, LutInputSpace::AppleLog);
  EXPECT_FALSE(spec.colour.pieces[1].any());
  ASSERT_EQ(spec.layers.size(), 1u);
  EXPECT_EQ(spec.layers[0].look.lut, 0);
  EXPECT_EQ(spec.layers[0].look.inputSpace, LutInputSpace::Rec709);
  EXPECT_FALSE(spec.empty());
  // A colour-only composition is not empty either (the clip alone with a look).
  ASSERT_TRUE(ParseCompositionJson(R"({"sources":[],"colour":{"dynamicRange":"keepHdr"}})", &spec).ok);
  EXPECT_FALSE(spec.empty());
  // Errors name the field.
  auto bad = [&](const std::string& j, const std::string& want) {
    const Status s = ParseCompositionJson(j, &spec);
    EXPECT_FALSE(s.ok) << j;
    EXPECT_NE(s.errorMessage.find(want), std::string::npos) << s.errorMessage;
  };
  bad(R"({"colour":{"dynamicRange":"hdr"}})", "dynamicRange");
  bad(R"({"colour":{"hdrFormat":"hdr10"}})", "hdrFormat");
  bad(R"({"colour":{"pieces":[{"lut":{"index":0}}]}})", "segments[0].colour.lut.index");
  bad(R"({"colour":{"luts":["/a"],"pieces":[{"lut":{"index":0,"strength":2}}]}})", "strength");
  bad(R"({"colour":{"pieces":[{"override":{"curve":"slog3"}}]}})", "curve");
  bad(R"({"colour":{"pieces":[{"override":{"primaries":3}}]}})", "primaries");
  bad(R"({"colour":{"luts":["/a"],"pieces":[{"lut":{"index":0,"inputSpace":"aces"}}]}})",
      "inputSpace");
}

namespace {

std::vector<SampleEntry> Frames(int n) {
  std::vector<SampleEntry> s(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) {
    s[i].ptsUs = i * 33333;
    s[i].dtsUs = s[i].ptsUs;
    s[i].flags = i == 0 ? kSampleKey : 0;
  }
  return s;
}

}  // namespace

TEST(ComposeE25Spec, EachSegmentAndLayerGetsItsOwnStage) {
  Timeline tl;
  tl.AssignImmutable(Frames(30));
  CompositionInput in;
  in.main.timeline = &tl;
  in.main.width = in.main.displayWidth = 64;
  in.main.height = in.main.displayHeight = 36;
  in.main.nominalFps = {30, 1};
  in.main.color = Video(9, 18);  // an HLG clip
  ASSERT_TRUE(BuildCompositionPlan({{0, 333330}, {333330, 666660}},
                                   {{tl.startUs(), tl.endUs(), false}}, &in.plan)
                  .ok);
  in.output = Out(1, 1);
  const auto warm = MakeLut3(5, WarmF);
  in.looks.resize(2);
  in.looks[1].colour = LutOps(warm, 5, LutInputSpace::Rec709);
  in.looks[1].colour.lut.texture3d = 3;
  auto c = Composition::Prepare(in);
  ASSERT_TRUE(c.ok()) << c.status.errorMessage;
  auto s0 = c.value.SceneAt(0);
  auto s1 = c.value.SceneAt(400000);
  ASSERT_TRUE(s0.ok() && s1.ok());
  const ColorStageDesc& a = s0.value.draws[0].colour;
  const ColorStageDesc& b = s1.value.draws[0].colour;
  EXPECT_TRUE(a.toneMap) << "HLG on SDR: tone mapped";
  EXPECT_EQ(a.lutMode, LutMode::None);
  EXPECT_EQ(b.lutMode, LutMode::Rec709) << "the second segment's LUT";
  EXPECT_EQ(b.ops.lut.texture3d, 3u);
  // A strength outside 0..1 or a LUT that was not uploaded is refused at Prepare.
  in.looks[1].colour.lut.strength = 1.5;
  EXPECT_FALSE(Composition::Prepare(in).ok());
  in.looks[1].colour.lut.strength = 1;
  in.looks[1].colour.lut.texture3d = 0;
  EXPECT_FALSE(Composition::Prepare(in).ok());
}

TEST(ComposeE25Stage, Bt709ColoursInABt2020ContainerComeBackAsThemselves) {
  // HDR content mastered inside BT.709 (most phone footage): its primaries and
  // secondaries carried in BT.2020 must not be desaturated on the way to SDR.
  Mat3 to2020;
  ASSERT_TRUE(GamutMatrix(1, 9, &to2020));
  const ColorStageDesc d = Stage(Video(9, 16, 203), Out(1, 1));  // no tone map below 203
  EXPECT_FALSE(d.toneMap);
  for (const Vec3& c : {Vec3{0.75, 0.75, 0}, Vec3{0, 0.75, 0.75}, Vec3{0, 0.75, 0},
                        Vec3{0.75, 0, 0.75}, Vec3{0.75, 0, 0}, Vec3{0, 0, 0.75},
                        Vec3{1, 0, 0}, Vec3{0.2, 0.9, 0.1}}) {
    const Vec3 lin709 = {203 * Bt1886Eotf(c[0]), 203 * Bt1886Eotf(c[1]), 203 * Bt1886Eotf(c[2])};
    const Vec3 lin2020 = Multiply(to2020, lin709);
    const Vec3 pq = {PqInverseEotf(lin2020[0]), PqInverseEotf(lin2020[1]),
                     PqInverseEotf(lin2020[2])};
    const Vec3 o = EvaluateColorStage(d, pq);
    for (int k = 0; k < 3; ++k) {
      EXPECT_NEAR(o[k] * 255, c[k] * 255, 0.5) << c[0] << "," << c[1] << "," << c[2] << " ch " << k;
    }
  }
}

// The preview's dynamic range: SDR (the export's picture) unless keepHdr was
// asked, the clip is HDR / Log, the display is HDR and the surface takes it.
TEST(ComposeE25Preview, ShowsHdrOnlyWhenAskedOnAnHdrDisplayWithASurface) {
  using sherpa_onnx::video::preview::PreviewHdrCaps;
  using sherpa_onnx::video::preview::ResolvePreviewDynamicRange;
  PreviewHdrCaps edr;
  edr.displayHdr = edr.hlgSurface = edr.pqSurface = true;
  const SourceColor pq = Video(9, 16);
  const SourceColor hlg = Video(9, 18);
  const SourceColor sdr = Video(1, 1);
  SourceColor log = Video(9, 18);
  log.log = LogCurve::AppleLog;

  auto d = ResolvePreviewDynamicRange(false, pq, edr);
  EXPECT_EQ(d.resolved, "sdr");
  EXPECT_EQ(d.request.range, DynamicRange::Sdr);
  EXPECT_EQ(d.transfer, 1);

  d = ResolvePreviewDynamicRange(true, sdr, edr);
  EXPECT_EQ(d.resolved, "sdr");
  EXPECT_EQ(d.reason, "the clip is SDR");

  d = ResolvePreviewDynamicRange(true, pq, edr);
  EXPECT_EQ(d.resolved, "pq");
  EXPECT_EQ(d.request.range, DynamicRange::KeepHdr);
  EXPECT_EQ(d.request.format, HdrFormat::Pq);
  EXPECT_EQ(d.transfer, 16);

  d = ResolvePreviewDynamicRange(true, hlg, edr);
  EXPECT_EQ(d.resolved, "hlg");
  EXPECT_EQ(d.transfer, 18);
  EXPECT_EQ(ResolvePreviewDynamicRange(true, log, edr).resolved, "hlg");

  // Only the other format there: that one.
  PreviewHdrCaps hlgOnly = edr;
  hlgOnly.pqSurface = false;
  EXPECT_EQ(ResolvePreviewDynamicRange(true, pq, hlgOnly).resolved, "hlg");

  // An SDR display or no HDR surface: SDR with the reason.
  PreviewHdrCaps sdrScreen = edr;
  sdrScreen.displayHdr = false;
  sdrScreen.why = "no EDR headroom";
  d = ResolvePreviewDynamicRange(true, pq, sdrScreen);
  EXPECT_EQ(d.resolved, "sdr");
  EXPECT_EQ(d.reason, "no EDR headroom");
  PreviewHdrCaps noSurface;
  noSurface.displayHdr = true;
  EXPECT_EQ(ResolvePreviewDynamicRange(true, hlg, noSurface).resolved, "sdr");

  // Without a registered provider (Android today): SDR.
  EXPECT_FALSE(sherpa_onnx::video::preview::CurrentPreviewHdrCaps().displayHdr);
}
