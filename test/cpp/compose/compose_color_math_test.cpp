// Compositor colour math against published reference values: transfer curves
// (BT.709, BT.1886, sRGB, PQ, HLG with OOTF), BT.2408 reference white, the
// BT.2087 / BT.2407 gamut matrices, YUV <-> RGB for BT.601 / 709 / 2020 in
// limited and full range (8-bit, 10-bit, x420), chroma siting, the BT.2390
// EETF and the tetrahedral 3D LUT.

#include "compose/ColorMath.h"

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

void ExpectMat(const Mat3& got, const Mat3& want, double tol, const char* what) {
  for (int i = 0; i < 9; ++i) {
    EXPECT_NEAR(got[i], want[i], tol) << what << " element " << i;
  }
}

/** Rounds a target sample back to its code (8-bit, `Unorm8`). */
int Code8(double sample) { return static_cast<int>(std::lround(sample * 255.0)); }

}  // namespace

// --- Transfer curves --------------------------------------------------------

TEST(ComposeColorMath, Bt709OetfMatchesBt709Formula) {
  // BT.709-6 item 1.2: V = 4.5 L below 0.018, 1.099 L^0.45 - 0.099 above.
  EXPECT_NEAR(Bt709Oetf(0.0), 0.0, 1e-12);
  EXPECT_NEAR(Bt709Oetf(0.01), 0.045, 1e-12);
  EXPECT_NEAR(Bt709Oetf(1.0), 1.0, 1e-12);
  EXPECT_NEAR(Bt709Oetf(0.18), 1.099 * std::pow(0.18, 0.45) - 0.099, 1e-12);
  // Both branches meet at the break point (within the rounding of 4.5 / 0.018).
  EXPECT_NEAR(Bt709Oetf(0.018), 0.081, 1e-3);
  // Not at 0.081 itself: with the rounded BT.709 constants the two branches
  // miss each other by 2.5e-4 there.
  for (double v : {0.0, 0.05, 0.3, 0.7, 1.0}) {
    EXPECT_NEAR(Bt709Oetf(Bt709InverseOetf(v)), v, 1e-12) << v;
  }
}

TEST(ComposeColorMath, Bt1886AndSrgbAreDifferentCurves) {
  // BT.1886 with Lw = 1, Lb = 0 is a pure 2.4 power.
  EXPECT_NEAR(Bt1886Eotf(0.5), std::pow(0.5, 2.4), 1e-12);
  EXPECT_NEAR(Bt1886InverseEotf(Bt1886Eotf(0.37)), 0.37, 1e-12);
  // IEC 61966-2-1: linear toe below 0.04045, ((V + 0.055) / 1.055)^2.4 above.
  EXPECT_NEAR(SrgbEotf(0.04), 0.04 / 12.92, 1e-12);
  EXPECT_NEAR(SrgbEotf(0.5), std::pow((0.5 + 0.055) / 1.055, 2.4), 1e-12);
  EXPECT_NEAR(SrgbEotf(1.0), 1.0, 1e-12);
  EXPECT_NEAR(SrgbInverseEotf(SrgbEotf(0.73)), 0.73, 1e-12);
  // The three SDR curves differ at mid grey.
  EXPECT_GT(std::fabs(Bt1886Eotf(0.5) - SrgbEotf(0.5)), 0.01);
  EXPECT_GT(std::fabs(Bt709InverseOetf(0.5) - Bt1886Eotf(0.5)), 0.01);
}

TEST(ComposeColorMath, PqMatchesSt2084AndBt2408Levels) {
  // ST 2084: 10000 cd/m2 is signal 1.0.
  EXPECT_NEAR(PqInverseEotf(10000.0), 1.0, 1e-9);
  EXPECT_NEAR(PqEotf(1.0), 10000.0, 1e-6);
  EXPECT_NEAR(PqEotf(0.0), 0.0, 1e-9);
  // BT.2408 table 1: 18 % grey 26 cd/m2 = 38 %, reference white 203 cd/m2 =
  // 58 %; 100 cd/m2 is the often quoted 0.508, 1000 cd/m2 is 0.752.
  EXPECT_NEAR(PqInverseEotf(26.0), 0.38, 0.005);
  EXPECT_NEAR(PqInverseEotf(203.0), 0.58, 0.005);
  EXPECT_NEAR(PqInverseEotf(100.0), 0.508, 0.0005);
  EXPECT_NEAR(PqInverseEotf(1000.0), 0.752, 0.0005);
  for (double n : {0.01, 1.0, 48.0, 203.0, 1000.0, 4000.0}) {
    EXPECT_NEAR(PqEotf(PqInverseEotf(n)), n, n * 1e-9) << n;
  }
}

TEST(ComposeColorMath, HlgMatchesBt2100AndBt2408Levels) {
  // BT.2100 table 5: E' = sqrt(3 E) up to E = 1/12 (E' = 0.5), then
  // a ln(12 E - b) + c; E = 1 gives E' = 1.
  EXPECT_NEAR(HlgOetf(1.0 / 12.0), 0.5, 1e-9);
  EXPECT_NEAR(HlgOetf(1.0), 1.0, 1e-6);
  EXPECT_NEAR(HlgOetf(0.01), std::sqrt(0.03), 1e-12);
  EXPECT_NEAR(HlgOetf(0.5), 0.17883277 * std::log(12.0 * 0.5 - 0.28466892) +
                                0.55991073, 1e-7);
  for (double v : {0.0, 0.2, 0.5, 0.75, 0.9, 1.0}) {
    EXPECT_NEAR(HlgOetf(HlgInverseOetf(v)), v, 1e-9) << v;
  }
  // System gamma 1.2 at the 1000 cd/m2 nominal peak (BT.2100 note 5e).
  EXPECT_NEAR(HlgSystemGamma(1000.0), 1.2, 1e-12);
  EXPECT_NEAR(HlgSystemGamma(2000.0), 1.2 + 0.42 * std::log10(2.0), 1e-12);
  // BT.2408 table 1 on a 1000 cd/m2 display: HLG 75 % is reference white
  // 203 cd/m2, HLG 38 % is the 18 % grey card at 26 cd/m2.
  const Vec3 white = HlgEotf({0.75, 0.75, 0.75}, 1000.0);
  EXPECT_NEAR(white[0], 203.0, 1.0);
  EXPECT_NEAR(white[1], 203.0, 1.0);
  const Vec3 grey = HlgEotf({0.38, 0.38, 0.38}, 1000.0);
  EXPECT_NEAR(grey[0], 26.0, 1.0);
  // HLG 100 % is the display peak.
  EXPECT_NEAR(HlgEotf({1.0, 1.0, 1.0}, 1000.0)[2], 1000.0, 1e-3);
}

TEST(ComposeColorMath, HlgOotfAppliesGammaOnLuminanceAndInverts) {
  // A colour: the OOTF scales every component by Lw * Ys^(gamma - 1).
  const Vec3 scene = {0.4, 0.2, 0.1};
  const double ys = 0.2627 * 0.4 + 0.6780 * 0.2 + 0.0593 * 0.1;
  const Vec3 d = HlgOotf(scene, 1000.0);
  const double k = 1000.0 * std::pow(ys, 0.2);
  EXPECT_NEAR(d[0], k * 0.4, 1e-9);
  EXPECT_NEAR(d[1], k * 0.2, 1e-9);
  EXPECT_NEAR(d[2], k * 0.1, 1e-9);
  const Vec3 back = HlgInverseOotf(d, 1000.0);
  for (int i = 0; i < 3; ++i) {
    EXPECT_NEAR(back[i], scene[i], 1e-9);
  }
  const Vec3 sig = {0.62, 0.41, 0.83};
  const Vec3 round = HlgInverseEotf(HlgEotf(sig, 1000.0), 1000.0);
  for (int i = 0; i < 3; ++i) {
    EXPECT_NEAR(round[i], sig[i], 1e-9);
  }
}

TEST(ComposeColorMath, Bt2408GraphicsWhiteIs203Nits) {
  EXPECT_DOUBLE_EQ(kBt2408ReferenceWhiteNits, 203.0);
  // 100 % SDR graphics white lands on PQ 58 % and HLG 75 %.
  EXPECT_NEAR(PqInverseEotf(kBt2408ReferenceWhiteNits), 0.58, 0.005);
  const Vec3 hlg = HlgInverseEotf({203.0, 203.0, 203.0}, kHlgNominalPeakNits);
  EXPECT_NEAR(hlg[0], 0.75, 0.002);
}

// --- BT.2390 EETF -------------------------------------------------------------

TEST(ComposeColorMath, Bt2390EetfKneeRollOffAndPeak) {
  EetfParams p;
  p.sourcePeakNits = 1000.0;
  p.targetPeakNits = 203.0;
  const double srcPeak = PqInverseEotf(1000.0);
  const double dstPeak = PqInverseEotf(203.0);
  // maxLum = target peak in the source's normalised PQ range; KS = 1.5 maxLum - 0.5.
  const double maxLum = dstPeak / srcPeak;
  const double ks = 1.5 * maxLum - 0.5;
  // Below the knee the signal is unchanged.
  const double low = 0.5 * ks * srcPeak;
  EXPECT_NEAR(Bt2390Eetf(low, p), low, 1e-12);
  // The source peak maps onto the target peak.
  EXPECT_NEAR(Bt2390Eetf(srcPeak, p), dstPeak, 1e-9);
  // Monotonic and never above the target peak.
  double prev = -1.0;
  for (int i = 0; i <= 200; ++i) {
    const double in = srcPeak * i / 200.0;
    const double out = Bt2390Eetf(in, p);
    EXPECT_GE(out, prev - 1e-12) << in;
    EXPECT_LE(out, dstPeak + 1e-9) << in;
    prev = out;
  }
  // Continuous at the knee.
  const double knee = ks * srcPeak;
  EXPECT_NEAR(Bt2390Eetf(knee + 1e-7, p), Bt2390Eetf(knee - 1e-7, p), 1e-6);
  // A target as bright as the source passes everything through.
  EetfParams same;
  same.sourcePeakNits = 1000.0;
  same.targetPeakNits = 1000.0;
  EXPECT_NEAR(Bt2390Eetf(0.6, same), 0.6, 1e-12);
}

// --- Gamut ----------------------------------------------------------------------

TEST(ComposeColorMath, GamutMatricesMatchBt2087AndBt2407) {
  Mat3 m709To2020;
  ASSERT_TRUE(GamutMatrix(h273::kPrimariesBt709, h273::kPrimariesBt2020, &m709To2020));
  // BT.2087-0 equation (4) (linear BT.709 RGB -> linear BT.2020 RGB).
  ExpectMat(m709To2020,
            {0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956},
            1e-4, "709->2020");
  Mat3 m2020To709;
  ASSERT_TRUE(GamutMatrix(h273::kPrimariesBt2020, h273::kPrimariesBt709, &m2020To709));
  // BT.2407-0 equation (2).
  ExpectMat(m2020To709,
            {1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187},
            1e-4, "2020->709");
  // White stays white; the round trip is the identity.
  const Vec3 w = Multiply(m709To2020, Vec3{1.0, 1.0, 1.0});
  for (double c : w) {
    EXPECT_NEAR(c, 1.0, 1e-12);
  }
  EXPECT_TRUE(IsIdentity(Multiply(m2020To709, m709To2020), 1e-12));
  Mat3 same;
  ASSERT_TRUE(GamutMatrix(h273::kPrimariesBt2020, h273::kPrimariesBt2020, &same));
  EXPECT_TRUE(IsIdentity(same));
}

TEST(ComposeColorMath, RgbToXyzOfBt709HasTheSrgbLuminanceRow) {
  Chromaticities c;
  ASSERT_TRUE(PrimariesChromaticities(h273::kPrimariesBt709, &c));
  const Mat3 m = RgbToXyz(c);
  // The Y row of BT.709 is its luma weights (IEC 61966-2-1 rounding: 4 digits).
  EXPECT_NEAR(m[3], 0.2126, 1e-4);
  EXPECT_NEAR(m[4], 0.7152, 1e-4);
  EXPECT_NEAR(m[5], 0.0722, 1e-4);
  ASSERT_TRUE(PrimariesChromaticities(h273::kPrimariesBt2020, &c));
  const Mat3 m2020 = RgbToXyz(c);
  EXPECT_NEAR(m2020[3], 0.2627, 1e-4);
  EXPECT_NEAR(m2020[5], 0.0593, 1e-4);
  EXPECT_FALSE(PrimariesChromaticities(h273::kUnspecified, &c));
}

TEST(ComposeColorMath, Bt601And709PrimariesShareOneGamutClass) {
  EXPECT_TRUE(SameGamutClass(h273::kPrimariesBt709, h273::kPrimariesBt601_525));
  EXPECT_TRUE(SameGamutClass(h273::kPrimariesBt601_625, h273::kUnspecified));
  EXPECT_TRUE(SameGamutClass(h273::kPrimariesBt2020, h273::kPrimariesBt2020));
  EXPECT_FALSE(SameGamutClass(h273::kPrimariesBt709, h273::kPrimariesBt2020));
  EXPECT_FALSE(SameGamutClass(h273::kPrimariesP3D65, h273::kPrimariesBt709));
}

// --- YUV <-> RGB ------------------------------------------------------------------

namespace {

struct Bar {
  const char* name;
  Vec3 rgb;
  int y, cb, cr;
};

// 100 % colour bars, 8-bit limited range. BT.709: SMPTE RP 219; BT.601: the
// classic BT.601 100 % bar values.
const Bar kBars709[] = {
    {"white", {1, 1, 1}, 235, 128, 128}, {"yellow", {1, 1, 0}, 219, 16, 138},
    {"cyan", {0, 1, 1}, 188, 154, 16},   {"green", {0, 1, 0}, 173, 42, 26},
    {"magenta", {1, 0, 1}, 78, 214, 230}, {"red", {1, 0, 0}, 63, 102, 240},
    {"blue", {0, 0, 1}, 32, 240, 118},   {"black", {0, 0, 0}, 16, 128, 128},
};
const Bar kBars601[] = {
    {"white", {1, 1, 1}, 235, 128, 128}, {"yellow", {1, 1, 0}, 210, 16, 146},
    {"cyan", {0, 1, 1}, 170, 166, 16},   {"green", {0, 1, 0}, 145, 54, 34},
    {"magenta", {1, 0, 1}, 106, 202, 222}, {"red", {1, 0, 0}, 81, 90, 240},
    {"blue", {0, 0, 1}, 41, 240, 110},   {"black", {0, 0, 0}, 16, 128, 128},
};

YuvPlaneFormat Fmt(int matrix, ColorRange range, int bits, PlaneLayout layout) {
  YuvPlaneFormat f;
  f.matrix = matrix;
  f.range = range;
  f.bitDepth = bits;
  f.layout = layout;
  return f;
}

void CheckBars(const Bar* bars, size_t n, int matrix) {
  const YuvPlaneFormat f = Fmt(matrix, ColorRange::Limited, 8, PlaneLayout::Unorm8);
  YuvToRgbParams toRgb;
  RgbToYuvParams toYuv;
  ASSERT_TRUE(MakeYuvToRgb(f, &toRgb));
  ASSERT_TRUE(MakeRgbToYuv(f, &toYuv));
  for (size_t i = 0; i < n; ++i) {
    const Bar& b = bars[i];
    const Vec3 s = EvaluateRgbToYuv(toYuv, b.rgb);
    EXPECT_EQ(Code8(s[0]), b.y) << b.name;
    EXPECT_EQ(Code8(s[1]), b.cb) << b.name;
    EXPECT_EQ(Code8(s[2]), b.cr) << b.name;
    // Back from the rounded codes: within the 8-bit code step.
    const Vec3 rgb = EvaluateYuvToRgb(toRgb, {b.y / 255.0, b.cb / 255.0, b.cr / 255.0});
    for (int c = 0; c < 3; ++c) {
      EXPECT_NEAR(rgb[c], b.rgb[c], 0.012) << b.name << " channel " << c;
    }
  }
}

}  // namespace

TEST(ComposeColorMath, Bt709LimitedBarsMatchRp219) {
  CheckBars(kBars709, sizeof(kBars709) / sizeof(kBars709[0]), h273::kMatrixBt709);
}

TEST(ComposeColorMath, Bt601LimitedBarsMatchBt601) {
  CheckBars(kBars601, sizeof(kBars601) / sizeof(kBars601[0]), h273::kMatrixBt601);
  // H.273 codes 5 and 6 carry the same BT.601 coefficients.
  LumaCoeffs a;
  LumaCoeffs b;
  ASSERT_TRUE(CoeffsForMatrix(h273::kMatrixBt470bg, &a));
  ASSERT_TRUE(CoeffsForMatrix(h273::kMatrixBt601, &b));
  EXPECT_DOUBLE_EQ(a.kr, b.kr);
  EXPECT_DOUBLE_EQ(a.kb, 0.114);
}

TEST(ComposeColorMath, Bt2020TenBitNarrowFollowsBt2020Equations) {
  // BT.2020-2 table 4: Kr 0.2627, Kb 0.0593; 10-bit narrow: Y' = 876 E'y + 64,
  // C = 896 E'c + 512.
  LumaCoeffs k;
  ASSERT_TRUE(CoeffsForMatrix(h273::kMatrixBt2020Ncl, &k));
  EXPECT_DOUBLE_EQ(k.kr, 0.2627);
  EXPECT_DOUBLE_EQ(k.kb, 0.0593);
  const YuvPlaneFormat f =
      Fmt(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10, PlaneLayout::Lsb16);
  RgbToYuvParams toYuv;
  ASSERT_TRUE(MakeRgbToYuv(f, &toYuv));
  auto code10 = [](double sample) { return std::lround(sample * 65535.0); };
  const Vec3 red = EvaluateRgbToYuv(toYuv, {1, 0, 0});
  EXPECT_EQ(code10(red[0]), std::lround(64 + 876 * 0.2627));
  EXPECT_EQ(code10(red[1]), std::lround(512 - 896 * 0.2627 / (2 * (1 - 0.0593))));
  EXPECT_EQ(code10(red[2]), 960);
  const Vec3 black = EvaluateRgbToYuv(toYuv, {0, 0, 0});
  EXPECT_EQ(code10(black[0]), 64);
  EXPECT_EQ(code10(black[1]), 512);
  const Vec3 white = EvaluateRgbToYuv(toYuv, {1, 1, 1});
  EXPECT_EQ(code10(white[0]), 940);
  YuvToRgbParams toRgb;
  ASSERT_TRUE(MakeYuvToRgb(f, &toRgb));
  const Vec3 rgb = EvaluateYuvToRgb(toRgb, {294 / 65535.0, 387 / 65535.0, 960 / 65535.0});
  EXPECT_NEAR(rgb[0], 1.0, 0.004);
  EXPECT_NEAR(rgb[1], 0.0, 0.004);
  EXPECT_NEAR(rgb[2], 0.0, 0.004);
}

TEST(ComposeColorMath, X420SamplesAreMsbAlignedCodes) {
  // G0: x420 r16Unorm samples were 0.062501 for code 64 and 0.316411 for 324.
  const double scale = CodeScale(PlaneLayout::Msb16, 10);
  EXPECT_NEAR(scale, 65535.0 / 64.0, 1e-9);
  EXPECT_NEAR(0.062501 * scale, 64.0, 0.01);
  EXPECT_NEAR(0.316411 * scale, 324.0, 0.01);
  // Black 64, luma range 876, chroma mid 512, chroma range 896.
  const CodeLevels l = LevelsFor(ColorRange::Limited, 10);
  EXPECT_DOUBLE_EQ(l.black, 64.0);
  EXPECT_DOUBLE_EQ(l.yRange, 876.0);
  EXPECT_DOUBLE_EQ(l.mid, 512.0);
  EXPECT_DOUBLE_EQ(l.cRange, 896.0);
  const YuvPlaneFormat f =
      Fmt(h273::kMatrixBt709, ColorRange::Limited, 10, PlaneLayout::Msb16);
  YuvToRgbParams p;
  ASSERT_TRUE(MakeYuvToRgb(f, &p));
  const double s64 = 64.0 * 64.0 / 65535.0;
  const double s512 = 512.0 * 64.0 / 65535.0;
  const double s940 = 940.0 * 64.0 / 65535.0;
  const Vec3 black = EvaluateYuvToRgb(p, {s64, s512, s512});
  const Vec3 white = EvaluateYuvToRgb(p, {s940, s512, s512});
  for (int c = 0; c < 3; ++c) {
    EXPECT_NEAR(black[c], 0.0, 1e-9);
    EXPECT_NEAR(white[c], 1.0, 1e-9);
  }
  // to_output for P010 / x420 writes the same MSB-aligned samples.
  RgbToYuvParams q;
  ASSERT_TRUE(MakeRgbToYuv(f, &q));
  EXPECT_NEAR(EvaluateRgbToYuv(q, {0, 0, 0})[0], s64, 1e-12);
  EXPECT_NEAR(EvaluateRgbToYuv(q, {1, 1, 1})[0], s940, 1e-12);
  EXPECT_NEAR(CodeScale(PlaneLayout::Unorm8, 8), 255.0, 1e-12);
  EXPECT_NEAR(CodeScale(PlaneLayout::Lsb16, 10), 65535.0, 1e-12);
}

TEST(ComposeColorMath, FullRangeUsesTheWholeCodeSpan) {
  const CodeLevels l8 = LevelsFor(ColorRange::Full, 8);
  EXPECT_DOUBLE_EQ(l8.black, 0.0);
  EXPECT_DOUBLE_EQ(l8.yRange, 255.0);
  EXPECT_DOUBLE_EQ(l8.mid, 128.0);
  EXPECT_DOUBLE_EQ(l8.cRange, 255.0);
  const CodeLevels l10 = LevelsFor(ColorRange::Full, 10);
  EXPECT_DOUBLE_EQ(l10.yRange, 1023.0);
  EXPECT_DOUBLE_EQ(l10.mid, 512.0);
  for (int m : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    const YuvPlaneFormat f = Fmt(m, ColorRange::Full, 8, PlaneLayout::Unorm8);
    YuvToRgbParams toRgb;
    RgbToYuvParams toYuv;
    ASSERT_TRUE(MakeYuvToRgb(f, &toRgb));
    ASSERT_TRUE(MakeRgbToYuv(f, &toYuv));
    const Vec3 black = EvaluateRgbToYuv(toYuv, {0, 0, 0});
    EXPECT_EQ(Code8(black[0]), 0);
    EXPECT_EQ(Code8(black[1]), 128);
    const Vec3 white = EvaluateRgbToYuv(toYuv, {1, 1, 1});
    EXPECT_EQ(Code8(white[0]), 255);
    EXPECT_EQ(Code8(white[2]), 128);
    // Round trip of a mid colour through the full-range matrices.
    const Vec3 rgb = {0.6, 0.3, 0.15};
    const Vec3 back = EvaluateYuvToRgb(toRgb, EvaluateRgbToYuv(toYuv, rgb));
    for (int c = 0; c < 3; ++c) {
      EXPECT_NEAR(back[c], rgb[c], 1e-12) << m;
    }
  }
}

TEST(ComposeColorMath, YuvToRgbClampsOutOfGamutCodes) {
  const YuvPlaneFormat f =
      Fmt(h273::kMatrixBt709, ColorRange::Limited, 8, PlaneLayout::Unorm8);
  YuvToRgbParams p;
  ASSERT_TRUE(MakeYuvToRgb(f, &p));
  // Super-white and below-black codes clip like libyuv's conversion.
  const Vec3 hi = EvaluateYuvToRgb(p, {254 / 255.0, 128 / 255.0, 128 / 255.0});
  const Vec3 lo = EvaluateYuvToRgb(p, {1 / 255.0, 128 / 255.0, 128 / 255.0});
  for (int c = 0; c < 3; ++c) {
    EXPECT_DOUBLE_EQ(hi[c], 1.0);
    EXPECT_DOUBLE_EQ(lo[c], 0.0);
  }
  YuvPlaneFormat rgbMatrix = f;
  rgbMatrix.matrix = h273::kMatrixRgb;
  EXPECT_FALSE(MakeYuvToRgb(rgbMatrix, &p));
}

TEST(ComposeColorMath, ChromaSitingOffsets) {
  // Left (H.264 / HEVC default, MPEG-2): luma column 0 sits on chroma texel 0's
  // centre, column 1 halfway to texel 1. Vertically centred.
  auto left = ChromaOffsetTexels(ChromaSiting::Left);
  EXPECT_DOUBLE_EQ(left[0], 0.25);
  EXPECT_DOUBLE_EQ(left[1], 0.0);
  // Column 0 centre (0.5) -> chroma 0.5 = texel 0's centre (weight 1).
  EXPECT_DOUBLE_EQ(0.5 / 2.0 + left[0], 0.5);
  // Column 1 centre (1.5) -> chroma 1.0: half texel 0, half texel 1.
  EXPECT_DOUBLE_EQ(1.5 / 2.0 + left[0], 1.0);
  auto center = ChromaOffsetTexels(ChromaSiting::Center);
  EXPECT_DOUBLE_EQ(center[0], 0.0);
  EXPECT_DOUBLE_EQ(center[1], 0.0);
  auto topLeft = ChromaOffsetTexels(ChromaSiting::TopLeft);
  EXPECT_DOUBLE_EQ(topLeft[0], 0.25);
  EXPECT_DOUBLE_EQ(topLeft[1], 0.25);
  EXPECT_DOUBLE_EQ(ChromaOffsetTexels(ChromaSiting::Bottom)[1], -0.25);
  YuvToRgbParams p;
  ASSERT_TRUE(MakeYuvToRgb(Fmt(h273::kMatrixBt709, ColorRange::Limited, 8,
                               PlaneLayout::Unorm8),
                           &p));
  EXPECT_DOUBLE_EQ(p.chromaOffset[0], 0.25);
}

// --- 3D LUT -----------------------------------------------------------------------

namespace {

std::vector<float> MakeLut(int n, Vec3 (*fn)(const Vec3&)) {
  std::vector<float> lut(static_cast<size_t>(n) * n * n * 3);
  for (int b = 0; b < n; ++b) {
    for (int g = 0; g < n; ++g) {
      for (int r = 0; r < n; ++r) {
        const Vec3 in = {r / double(n - 1), g / double(n - 1), b / double(n - 1)};
        const Vec3 out = fn(in);
        const size_t i = (static_cast<size_t>(b) * n * n + g * n + r) * 3;
        lut[i] = static_cast<float>(out[0]);
        lut[i + 1] = static_cast<float>(out[1]);
        lut[i + 2] = static_cast<float>(out[2]);
      }
    }
  }
  return lut;
}

}  // namespace

TEST(ComposeColorMath, TetrahedralLutReproducesAffineFunctions) {
  auto ident = MakeLut(17, [](const Vec3& v) { return v; });
  auto affine = MakeLut(5, [](const Vec3& v) {
    return Vec3{0.1 + 0.5 * v[0] + 0.2 * v[1], 0.3 * v[2] + 0.6 * v[1],
                0.9 - 0.4 * v[0] + 0.1 * v[2]};
  });
  // Channel swap (r <- g <- b <- r): exercises every tetrahedron.
  auto swap = MakeLut(3, [](const Vec3& v) { return Vec3{v[1], v[2], v[0]}; });
  const Lut3D li{17, ident.data()};
  const Lut3D la{5, affine.data()};
  const Lut3D ls{3, swap.data()};
  const Vec3 probes[] = {{0.0, 0.0, 0.0}, {1.0, 1.0, 1.0}, {0.13, 0.77, 0.42},
                         {0.9, 0.1, 0.5},  {0.33, 0.33, 0.9}, {0.6, 0.95, 0.05}};
  for (const Vec3& v : probes) {
    const Vec3 a = SampleLutTetrahedral(li, v);
    const Vec3 b = SampleLutTetrahedral(la, v);
    const Vec3 c = SampleLutTetrahedral(ls, v);
    const Vec3 want = {0.1 + 0.5 * v[0] + 0.2 * v[1], 0.3 * v[2] + 0.6 * v[1],
                       0.9 - 0.4 * v[0] + 0.1 * v[2]};
    for (int i = 0; i < 3; ++i) {
      EXPECT_NEAR(a[i], v[i], 1e-6);
      EXPECT_NEAR(b[i], want[i], 1e-6);
    }
    EXPECT_NEAR(c[0], v[1], 1e-6);
    EXPECT_NEAR(c[1], v[2], 1e-6);
    EXPECT_NEAR(c[2], v[0], 1e-6);
  }
  // Inputs outside 0..1 clamp to the cube.
  const Vec3 out = SampleLutTetrahedral(li, {-0.5, 1.5, 0.5});
  EXPECT_NEAR(out[0], 0.0, 1e-6);
  EXPECT_NEAR(out[1], 1.0, 1e-6);
}

TEST(ComposeColorMath, TetrahedralLutIsNotTrilinearOnACurvedLut) {
  // Tetrahedral and trilinear differ off the diagonal on a non-affine LUT;
  // the value below is the tetrahedral one (r > g > b: weights on the
  // corners 000, 100, 110, 111).
  auto sq = MakeLut(2, [](const Vec3& v) { return Vec3{v[0] * v[1], 0, 0}; });
  const Lut3D l{2, sq.data()};
  const Vec3 out = SampleLutTetrahedral(l, {0.8, 0.5, 0.2});
  // c = c000 + (c100 - c000) r + (c110 - c100) g + (c111 - c110) b with only
  // c110 = c111 = 1: = 0 + 0 + 0.5 + 0 = 0.5 (trilinear would give 0.4).
  EXPECT_NEAR(out[0], 0.5, 1e-6);
}

TEST(ComposeColorMath, MatrixHelpers) {
  const Mat3 a = {2, 0, 1, 1, 3, 0, 0, 1, 4};
  EXPECT_TRUE(IsIdentity(Multiply(a, Inverse(a)), 1e-12));
  EXPECT_TRUE(IsIdentity(Identity3()));
  const Vec3 v = Multiply(a, Vec3{1, 2, 3});
  EXPECT_DOUBLE_EQ(v[0], 5);
  EXPECT_DOUBLE_EQ(v[1], 7);
  EXPECT_DOUBLE_EQ(v[2], 14);
  EXPECT_EQ(MatrixCode(ColorMatrix::Bt2020), 9);
  EXPECT_EQ(MatrixCode(ColorMatrix::Bt601), 6);
  EXPECT_DOUBLE_EQ(CoeffsFor(ColorMatrix::Bt709).kr, 0.2126);
}
