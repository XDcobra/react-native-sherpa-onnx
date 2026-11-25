// G3: the SurfaceTexture colour probe maths (compose/ExternalColour.h) and the
// crop-shrink removal. Synthetic drivers stand in for the measured ones: the
// emulator's (BT.601 whatever the tag), the MediaTek phone's (the stream's own
// matrix, unclamped), a clamping one, a tone-mapping one, 8-bit-only ones.

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

#include <gtest/gtest.h>

#include "compose/ExternalColour.h"
#include "compose/ShaderUniforms.h"
#include "reference_renderer.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace {

constexpr double kFit[][3] = {{0.12, 0, 0},     {0.5, 0, 0},     {0.88, 0, 0},
                              {0.5, -0.18, 0},  {0.5, 0.18, 0},  {0.5, 0, -0.18},
                              {0.5, 0, 0.18},   {0.5, 0.18, 0.18}, {0.5, -0.18, -0.18}};
constexpr double kCheckRgb[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 1, 1},
                                   {1, 0, 1}, {1, 1, 0}, {0.75, 0, 0}};

/** The probe clip's codes for a stream of `matrix` / `range` (as the generator writes). */
std::vector<Vec3> ClipCodes(int matrix, ColorRange range, int bitDepth) {
  const CodeLevels l = LevelsFor(range, bitDepth);
  std::vector<Vec3> codes;
  for (const auto& f : kFit) {
    codes.push_back({std::round(l.black + f[0] * l.yRange), std::round(l.mid + f[1] * l.cRange),
                     std::round(l.mid + f[2] * l.cRange)});
  }
  YuvPlaneFormat pf;
  pf.matrix = matrix;
  pf.range = range;
  pf.bitDepth = bitDepth;
  pf.layout = PlaneLayout::Lsb16;  // sample = code / 65535
  RgbToYuvParams to;
  MakeRgbToYuv(pf, &to);
  for (const auto& rgb : kCheckRgb) {
    const Vec3 s = EvaluateRgbToYuv(to, {rgb[0], rgb[1], rgb[2]});
    codes.push_back({std::round(s[0] * 65535), std::round(s[1] * 65535), std::round(s[2] * 65535)});
  }
  return codes;
}

/** Measures a driver: `value = driver(code)` for every patch of the clip. */
std::vector<ProbeSample> Measure(const std::vector<Vec3>& codes,
                                 const std::function<Vec3(const Vec3&)>& driver) {
  std::vector<ProbeSample> out;
  for (size_t i = 0; i < codes.size(); ++i) {
    out.push_back({codes[i], driver(codes[i]), i < 9});
  }
  return out;
}

std::function<Vec3(const Vec3&)> StandardDriver(int matrix, ColorRange range, int bitDepth) {
  AffineMap m;
  StandardDecode(matrix, range, bitDepth, &m);
  return [m](const Vec3& c) { return Apply(m, c); };
}

double Quant8(double v) { return std::round(v * 255.0) / 255.0; }

/** The reference input stage (`yuv_to_rgb` on the CPU) for one code triple. */
Vec3 ReferenceRgb(const Vec3& code, int matrix, ColorRange range, int bitDepth) {
  YuvPlaneFormat pf;
  pf.matrix = matrix;
  pf.range = range;
  pf.bitDepth = bitDepth;
  pf.layout = bitDepth > 8 ? PlaneLayout::Lsb16 : PlaneLayout::Unorm8;
  YuvToRgbParams p;
  MakeYuvToRgb(pf, &p);
  const double cs = CodeScale(pf.layout, bitDepth);
  reference::Planes planes(2, 2);
  for (auto& y : planes.y) y = code[0] / cs;
  planes.uv[0] = code[1] / cs;
  planes.uv[1] = code[2] / cs;
  const reference::Image img = reference::YuvToRgb(planes, p);
  const auto px = img.Get(0, 0);
  return {px[0], px[1], px[2]};
}

/** The external stage on the CPU: `clamp(undo * value + bias)`. */
Vec3 UndoStage(const ExternalPlan& plan, const Vec3& v) {
  const Vec3 r = Multiply(plan.undo, v);
  Vec3 out;
  for (int k = 0; k < 3; ++k) out[k] = std::min(1.0, std::max(0.0, r[k] + plan.undoBias[k]));
  return out;
}

TEST(ComposeExternalColour, StandardDecodeIsTheInputStage) {
  for (int matrix : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
      for (int bits : {8, 10}) {
        AffineMap m;
        ASSERT_TRUE(StandardDecode(matrix, range, bits, &m));
        for (const Vec3& c : ClipCodes(matrix, range, bits)) {
          const Vec3 a = Apply(m, c);
          const Vec3 ref = ReferenceRgb(c, matrix, range, bits);
          for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(std::min(1.0, std::max(0.0, a[k])), ref[k], 1e-9)
                << matrix << " " << static_cast<int>(range) << " " << bits;
          }
        }
      }
    }
  }
}

TEST(ComposeExternalColour, FitRecoversAnAffineDriver) {
  const auto codes = ClipCodes(h273::kMatrixBt709, ColorRange::Limited, 8);
  const auto samples = Measure(codes, StandardDriver(h273::kMatrixBt601, ColorRange::Limited, 8));
  AffineMap fit;
  double rms = 1;
  ASSERT_TRUE(FitAffine(samples, &fit, &rms));
  EXPECT_LT(rms, 1e-12);
  const DriverMatch m = ClassifyDriver(fit, 8);
  EXPECT_EQ(m.matrix, h273::kMatrixBt601);
  EXPECT_EQ(m.range, ColorRange::Limited);
  EXPECT_LT(m.error, 1e-9);
}

// The emulator: BT.601 limited for BT.709 / BT.2020 streams, unclamped float.
// The plan undoes it, and the undone values equal the reference input stage.
TEST(ComposeExternalColour, EmulatorDriverIsUndone) {
  for (int stream : {h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    const auto codes = ClipCodes(stream, ColorRange::Limited, 8);
    const auto samples =
        Measure(codes, StandardDriver(h273::kMatrixBt601, ColorRange::Limited, 8));
    const ExternalPlan plan = PlanDriverRgb(samples, stream, ColorRange::Limited, 8);
    ASSERT_EQ(plan.mode, ExternalMode::DriverUndo) << plan.why;
    EXPECT_EQ(plan.driver.matrix, h273::kMatrixBt601);
    for (const auto& s : samples) {
      const Vec3 got = UndoStage(plan, s.value);
      const Vec3 want = ReferenceRgb(s.code, stream, ColorRange::Limited, 8);
      for (int k = 0; k < 3; ++k) EXPECT_NEAR(got[k], want[k], 1e-9);
    }
  }
}

// The same driver with an 8-bit RGB intermediate still fits within tolerance.
TEST(ComposeExternalColour, EightBitDriverRgbStillUndone) {
  const auto codes = ClipCodes(h273::kMatrixBt709, ColorRange::Limited, 8);
  AffineMap d;
  StandardDecode(h273::kMatrixBt601, ColorRange::Limited, 8, &d);
  const auto samples = Measure(codes, [&](const Vec3& c) {
    const Vec3 v = Apply(d, c);
    return Vec3{Quant8(v[0]), Quant8(v[1]), Quant8(v[2])};
  });
  // Rounding to 8 bits keeps values outside 0..1 here only because Quant8
  // does not clamp: an unclamped half-float driver.
  const ExternalPlan plan = PlanDriverRgb(samples, h273::kMatrixBt709, ColorRange::Limited, 8);
  EXPECT_EQ(plan.mode, ExternalMode::DriverUndo) << plan.why;
  EXPECT_LE(plan.checkError, 2.0 / 255.0);
}

// A driver that clamps to 0..1 loses the saturated bars: no undo can bring
// them back, so the stream takes the upload path.
TEST(ComposeExternalColour, ClampingDriverTakesUpload) {
  const auto codes = ClipCodes(h273::kMatrixBt709, ColorRange::Limited, 8);
  AffineMap d;
  StandardDecode(h273::kMatrixBt601, ColorRange::Limited, 8, &d);
  const auto samples = Measure(codes, [&](const Vec3& c) {
    const Vec3 v = Apply(d, c);
    return Vec3{std::min(1.0, std::max(0.0, v[0])), std::min(1.0, std::max(0.0, v[1])),
                std::min(1.0, std::max(0.0, v[2]))};
  });
  const ExternalPlan plan = PlanDriverRgb(samples, h273::kMatrixBt709, ColorRange::Limited, 8);
  EXPECT_EQ(plan.mode, ExternalMode::Upload);
  EXPECT_GT(plan.checkError, 2.0 / 255.0);
}

// A driver that outputs grey only (every channel the luma) has a singular
// colour map: no undo exists, so the stream uploads; the plan never carries a
// NaN matrix.
TEST(ComposeExternalColour, ASingularDriverMapTakesUploadWithoutNaN) {
  const auto codes = ClipCodes(h273::kMatrixBt709, ColorRange::Limited, 8);
  const auto samples = Measure(codes, [&](const Vec3& c) {
    const double y = (c[0] - 16.0 / 255.0) / (219.0 / 255.0);
    return Vec3{y, y, y};
  });
  const ExternalPlan plan = PlanDriverRgb(samples, h273::kMatrixBt709, ColorRange::Limited, 8);
  EXPECT_EQ(plan.mode, ExternalMode::Upload) << plan.why;
  EXPECT_NE(plan.why.find("singular"), std::string::npos) << plan.why;
  for (double v : plan.undo) EXPECT_TRUE(std::isfinite(v));
  for (double v : plan.driverToCodes.m) EXPECT_TRUE(std::isfinite(v));
}

// The phone (MediaTek, P): the stream's own matrix, so the driver is used as
// is, with an exact identity.
TEST(ComposeExternalColour, MatchingDriverIsUsedAsIs) {
  for (int stream : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
      const auto codes = ClipCodes(stream, range, 8);
      const auto samples = Measure(codes, StandardDriver(stream, range, 8));
      const ExternalPlan plan = PlanDriverRgb(samples, stream, range, 8);
      ASSERT_EQ(plan.mode, ExternalMode::DriverAsIs) << plan.why;
      EXPECT_TRUE(IsIdentity(plan.undo));
      EXPECT_EQ(plan.undoBias, (Vec3{0, 0, 0}));
    }
  }
  // BT.601 has two H.273 codes; a driver classified as 6 matches a stream tagged 5.
  const auto codes = ClipCodes(h273::kMatrixBt470bg, ColorRange::Limited, 8);
  const auto samples = Measure(codes, StandardDriver(h273::kMatrixBt601, ColorRange::Limited, 8));
  EXPECT_EQ(PlanDriverRgb(samples, h273::kMatrixBt470bg, ColorRange::Limited, 8).mode,
            ExternalMode::DriverAsIs);
}

// A full-range stream read as limited by the driver is undone, too.
TEST(ComposeExternalColour, RangeMismatchIsUndone) {
  const auto codes = ClipCodes(h273::kMatrixBt601, ColorRange::Full, 8);
  const auto samples =
      Measure(codes, StandardDriver(h273::kMatrixBt601, ColorRange::Limited, 8));
  const ExternalPlan plan = PlanDriverRgb(samples, h273::kMatrixBt601, ColorRange::Full, 8);
  ASSERT_EQ(plan.mode, ExternalMode::DriverUndo) << plan.why;
  EXPECT_EQ(plan.driver.range, ColorRange::Limited);
  for (const auto& s : samples) {
    const Vec3 got = UndoStage(plan, s.value);
    const Vec3 want = ReferenceRgb(s.code, h273::kMatrixBt601, ColorRange::Full, 8);
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(got[k], want[k], 1e-9);
  }
}

// A tone-mapping (non-affine) driver response is not undone.
TEST(ComposeExternalColour, NonAffineDriverTakesUpload) {
  const auto codes = ClipCodes(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  AffineMap d;
  StandardDecode(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10, &d);
  const auto samples = Measure(codes, [&](const Vec3& c) {
    const Vec3 v = Apply(d, c);
    return Vec3{std::pow(std::max(0.0, v[0]), 0.7), std::pow(std::max(0.0, v[1]), 0.7),
                std::pow(std::max(0.0, v[2]), 0.7)};
  });
  EXPECT_EQ(PlanDriverRgb(samples, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10).mode,
            ExternalMode::Upload);
}

// 10-bit through the driver: 8-bit RGB loses the precision (upload); float
// RGB keeps it.
TEST(ComposeExternalColour, TenBitNeedsTenBitPrecision) {
  const auto codes = ClipCodes(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  AffineMap d;
  StandardDecode(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10, &d);
  const auto coarse = Measure(codes, [&](const Vec3& c) {
    const Vec3 v = Apply(d, c);
    return Vec3{Quant8(v[0]), Quant8(v[1]), Quant8(v[2])};
  });
  const ExternalPlan p8 = PlanDriverRgb(coarse, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  EXPECT_EQ(p8.mode, ExternalMode::Upload) << p8.why;
  const auto fine = Measure(codes, [&](const Vec3& c) { return Apply(d, c); });
  EXPECT_EQ(PlanDriverRgb(fine, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10).mode,
            ExternalMode::DriverAsIs);
}

// GL_EXT_YUV_target: raw samples (code / 255 on the phone for 8-bit) give
// uniforms that reproduce the reference input stage.
TEST(ComposeExternalColour, YuvTargetPlanReproducesTheStream) {
  for (int stream : {h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
      const auto codes = ClipCodes(stream, range, 8);
      const auto samples =
          Measure(codes, [](const Vec3& c) { return Vec3{c[0] / 255, c[1] / 255, c[2] / 255}; });
      const ExternalPlan plan = PlanYuvTarget(samples, stream, range, 8);
      ASSERT_EQ(plan.mode, ExternalMode::YuvTarget) << plan.why;
      for (const auto& s : samples) {
        const Vec3 got = EvaluateYuvToRgb(plan.yuv, s.value);
        const Vec3 want = ReferenceRgb(s.code, stream, range, 8);
        for (int k = 0; k < 3; ++k) EXPECT_NEAR(got[k], want[k], 1e-9);
      }
    }
  }
}

// 10-bit raw samples: normalised 10-bit (any scale) is planned; samples that
// were rounded to 8 bits (the phone returned 16/255 for code 64) are not.
TEST(ComposeExternalColour, YuvTargetTenBitPrecision) {
  const auto codes = ClipCodes(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  const auto ten = Measure(codes, [](const Vec3& c) {
    return Vec3{c[0] / 1023, c[1] / 1023, c[2] / 1023};
  });
  const ExternalPlan p10 = PlanYuvTarget(ten, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  ASSERT_EQ(p10.mode, ExternalMode::YuvTarget) << p10.why;
  for (const auto& s : ten) {
    const Vec3 got = EvaluateYuvToRgb(p10.yuv, s.value);
    const Vec3 want = ReferenceRgb(s.code, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(got[k], want[k], 1e-9);
  }
  const auto eight = Measure(codes, [](const Vec3& c) {
    return Vec3{std::round(c[0] / 4) / 255, std::round(c[1] / 4) / 255, std::round(c[2] / 4) / 255};
  });
  EXPECT_EQ(PlanYuvTarget(eight, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10).mode,
            ExternalMode::Upload);
}

/** Texel row (0 = top of the buffer) that the stage samples for picture row r. */
double SampledRow(const float m[16], int r, int visible, int buffer) {
  const double vy = (r + 0.5) / visible;  // vUv.y, 0 = top
  const double t = 1.0 - vy;              // the shader's input
  const double st = m[5] * t + m[13];     // GL texture t (0 = first buffer row)
  return st * buffer;
}

// The 1088-row buffer of a 1080p decode: the platform's shrunk mapping is off
// by up to one row at the edges; the exact one samples every row centre.
TEST(ComposeExternalColour, CropShrinkRemoved) {
  for (float shrink : {1.0f, 0.5f}) {
    float st[16];
    SurfaceTextureTransformForCrop(1920, 1088, 1920, 1080, shrink, st);
    EXPECT_GT(std::fabs(SampledRow(st, 0, 1080, 1088) - 0.5), 0.4);
    float exact[16];
    ASSERT_TRUE(RemoveCropShrink(st, 1920, 1080, exact));
    for (int r : {0, 1, 539, 1078, 1079}) {
      EXPECT_NEAR(SampledRow(exact, r, 1080, 1088), r + 0.5, 1e-3) << r;
    }
    EXPECT_FLOAT_EQ(exact[0], 1.0f);
    EXPECT_FLOAT_EQ(exact[12], 0.0f);
  }
  // Width and height cropped (a 1916 x 1076 crop of 1920 x 1088).
  float st[16];
  SurfaceTextureTransformForCrop(1920, 1088, 1916, 1076, 1.0f, st);
  float exact[16];
  ASSERT_TRUE(RemoveCropShrink(st, 1916, 1076, exact));
  EXPECT_NEAR(exact[0] * 1920, 1916, 1e-2);
  EXPECT_NEAR(exact[12], 0, 1e-6);
  EXPECT_NEAR(SampledRow(exact, 1075, 1076, 1088), 1075.5, 1e-2);
}

TEST(ComposeExternalColour, CropShrinkLeavesOtherMatricesAlone) {
  // The emulator and the phone at 1080p: a pure flip, nothing to remove.
  const float flip[16] = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};
  float out[16];
  EXPECT_FALSE(RemoveCropShrink(flip, 1920, 1080, out));
  for (int i = 0; i < 16; ++i) EXPECT_EQ(out[i], flip[i]);
  // A rotated buffer transform: unchanged.
  const float rot[16] = {0, -1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1};
  EXPECT_FALSE(RemoveCropShrink(rot, 1080, 1920, out));
  for (int i = 0; i < 16; ++i) EXPECT_EQ(out[i], rot[i]);
}

// --- Chroma siting of the YUV_target reconstruction ------------------------------

/** A driver's reconstruction of one chroma row: texel values `c` at luma pixel x. */
double Reconstruct(const std::vector<double>& c, double centre, double siting, bool nearest) {
  const int n = static_cast<int>(c.size());
  if (nearest) {
    const int j = std::clamp(static_cast<int>(std::floor(centre / 2.0)), 0, n - 1);
    return c[static_cast<size_t>(j)];
  }
  // Texel j sits at luma 2j + 0.5 + siting.
  const double t = (centre - 0.5 - siting) / 2.0;
  const int j0 = static_cast<int>(std::floor(t));
  const double f = t - j0;
  auto at = [&](int j) { return c[static_cast<size_t>(std::clamp(j, 0, n - 1))]; };
  return at(j0) * (1 - f) + at(j0 + 1) * f;
}

/**
 * The probe clip's edges as a driver sited at `siting` (or nearest) gives
 * them: 4 x 32-px patches per row with chroma steps at x = 32, 64, 96.
 */
std::vector<ChromaEdgeProfile> DriverEdges(double siting, bool nearest, double sampleShift = 0) {
  const std::vector<double> patchChroma = {0.50, 0.34, 0.66, 0.30};
  std::vector<double> c;
  for (double v : patchChroma) c.insert(c.end(), 16, v);  // 16 chroma texels per patch
  std::vector<ChromaEdgeProfile> out;
  for (int e = 1; e < 4; ++e) {
    ChromaEdgeProfile p;
    p.edge = 32 * e;
    p.first = p.edge - 4;
    p.nearValue = patchChroma[static_cast<size_t>(e - 1)];
    p.farValue = patchChroma[static_cast<size_t>(e)];
    for (int k = 0; k < 8; ++k) {
      p.values.push_back(Reconstruct(c, p.first + k + 0.5 + sampleShift, siting, nearest));
    }
    out.push_back(p);
  }
  return out;
}

TEST(ComposeExternalColour, ChromaPhaseOfACentreSitedDriver) {
  // Mali-G57 on the A03: centre-sited. H.264 wants left (0): sample half a pixel right.
  const ChromaPhase x = FitChromaPhase(DriverEdges(0.5, false), 0.0);
  ASSERT_TRUE(x.measured) << x.why;
  EXPECT_NEAR(x.siting, 0.5, 1e-3);
  EXPECT_NEAR(x.shift, 0.5, 1e-3);
  EXPECT_EQ(x.edges, 3);
  EXPECT_LT(x.rms, 1e-3);
  // Vertically the stream is centred: nothing to do.
  const ChromaPhase y = FitChromaPhase(DriverEdges(0.5, false), 0.5);
  ASSERT_TRUE(y.measured);
  EXPECT_NEAR(y.shift, 0.0, 1e-3);
}

TEST(ComposeExternalColour, ChromaPhaseOfALeftSitedDriverIsNoShift) {
  const ChromaPhase x = FitChromaPhase(DriverEdges(0.0, false), 0.0);
  ASSERT_TRUE(x.measured) << x.why;
  EXPECT_NEAR(x.shift, 0.0, 1e-3);
  const ChromaPhase off = FitChromaPhase(DriverEdges(0.3, false), 0.0);
  EXPECT_NEAR(off.shift, 0.3, 1e-3);
}

TEST(ComposeExternalColour, ShiftedSamplingOfTheDriverIsTheStreamSiting) {
  // The input stage samples the centre-sited driver at +shift: every pixel
  // across the edges equals a left-sited reconstruction.
  const ChromaPhase x = FitChromaPhase(DriverEdges(0.5, false), 0.0);
  ASSERT_TRUE(x.measured);
  const auto shifted = DriverEdges(0.5, false, x.shift);
  const auto left = DriverEdges(0.0, false);
  double worst = 0;
  for (size_t e = 0; e < left.size(); ++e) {
    for (size_t k = 0; k < left[e].values.size(); ++k) {
      worst = std::max(worst, std::fabs(shifted[e].values[k] - left[e].values[k]));
    }
  }
  EXPECT_LT(worst, 1e-3);
  // Unshifted, the centre-sited driver is far off (the red case: 1/4 of each step).
  const auto raw = DriverEdges(0.5, false);
  double rawWorst = 0;
  for (size_t e = 0; e < left.size(); ++e) {
    for (size_t k = 0; k < left[e].values.size(); ++k) {
      rawWorst = std::max(rawWorst, std::fabs(raw[e].values[k] - left[e].values[k]));
    }
  }
  EXPECT_GT(rawWorst, 0.05);
}

TEST(ComposeExternalColour, ChromaPhaseRefusesANearestDriverAndFlatClips) {
  const ChromaPhase nearest = FitChromaPhase(DriverEdges(0, true), 0.0);
  EXPECT_FALSE(nearest.measured);
  EXPECT_DOUBLE_EQ(nearest.shift, 0.0);
  EXPECT_GT(nearest.edges, 0);
  auto flat = DriverEdges(0.5, false);
  for (auto& p : flat) p.farValue = p.nearValue;  // no step anywhere
  const ChromaPhase none = FitChromaPhase(flat, 0.0);
  EXPECT_FALSE(none.measured);
  EXPECT_EQ(none.edges, 0);
  EXPECT_DOUBLE_EQ(none.shift, 0.0);
}

TEST(ComposeExternalColour, ChromaPhaseSurvivesCodingNoise) {
  auto noisy = DriverEdges(0.5, false);
  unsigned seed = 7;
  for (auto& p : noisy) {
    for (double& v : p.values) {
      seed = seed * 1103515245u + 12345u;
      v += (static_cast<double>((seed >> 16) & 0x7fff) / 32767.0 - 0.5) * (3.0 / 255.0);
    }
  }
  const ChromaPhase x = FitChromaPhase(noisy, 0.0);
  ASSERT_TRUE(x.measured) << x.why;
  EXPECT_NEAR(x.shift, 0.5, 0.06);
}

TEST(ComposeExternalColour, ChromaShiftReachesTheExternalUniforms) {
  const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  YuvToRgbParams p;
  p.chromaOffset = {0.25, 0.0};  // +0.5 luma px
  const ExternalUniforms u = PackExternalYuv(identity, p, 160, 120);
  EXPECT_FLOAT_EQ(u.chroma[0], 0.5f / 160.0f);
  EXPECT_FLOAT_EQ(u.chroma[1], 0.0f);
  // The last chroma sample of a centre-sited driver: luma 159, never the padding.
  EXPECT_FLOAT_EQ(u.chroma[2], 159.0f / 160.0f);
  EXPECT_FLOAT_EQ(u.chroma[3], 1.0f);
  const ExternalUniforms none = PackExternalYuv(identity, YuvToRgbParams{}, 160, 120);
  EXPECT_FLOAT_EQ(none.chroma[0], 0.0f);
  EXPECT_FLOAT_EQ(none.chroma[2], 1.0f);
}

TEST(ComposeExternalColour, ShiftedDriverUniformsSplitTheUndo) {
  // A BT.601 driver on a BT.709 stream: the shifted stage reads codes from
  // two samples and decodes them with the stream's matrix. With both samples
  // equal it is the one-sample undo.
  AffineMap driver, stream;
  ASSERT_TRUE(StandardDecode(6, ColorRange::Limited, 8, &driver));
  ASSERT_TRUE(StandardDecode(1, ColorRange::Limited, 8, &stream));
  const AffineMap toCodes = Inverse(driver);
  const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  const ExternalUniforms flat = PackExternalShifted(identity, toCodes, stream, 0, 0, 160, 120);
  EXPECT_FLOAT_EQ(flat.chroma[0], 0.0f);
  const ExternalUniforms u = PackExternalShifted(identity, toCodes, stream, 0.5, 0, 160, 120);
  EXPECT_FLOAT_EQ(u.chroma[0], 0.5f / 160.0f);
  EXPECT_FLOAT_EQ(u.chroma[2], 159.0f / 160.0f);
  const Vec3 code = {120, 90, 170};
  const Vec3 d = Apply(driver, code);
  // The shader's shifted branch, on the CPU.
  auto dot = [](const float* r, const Vec3& v) { return r[0] * v[0] + r[1] * v[1] + r[2] * v[2]; };
  const Vec3 c = {dot(u.undo0, d) + u.undoBias[0], dot(u.undo1, d) + u.undoBias[1],
                  dot(u.undo2, d) + u.undoBias[2]};
  const Vec3 got = {dot(u.m0, c) + u.bias[0], dot(u.m1, c) + u.bias[1], dot(u.m2, c) + u.bias[2]};
  const Vec3 want = Apply(stream, code);
  // The one-sample branch of the zero-shift pack gives the same.
  const Vec3 one = {dot(flat.undo0, d) + flat.undoBias[0], dot(flat.undo1, d) + flat.undoBias[1],
                    dot(flat.undo2, d) + flat.undoBias[2]};
  for (int k = 0; k < 3; ++k) {
    EXPECT_NEAR(got[k], want[k], 1e-5) << k;
    EXPECT_NEAR(one[k], want[k], 1e-5) << k;
  }
}

TEST(ComposeExternalColour, DriverPlanCarriesItsSplit) {
  // PlanDriverRgb keeps driver RGB -> codes and the stream decode apart, so
  // the input stage can shift chroma in code space.
  std::vector<ProbeSample> samples;
  AffineMap driver, stream;
  ASSERT_TRUE(StandardDecode(6, ColorRange::Limited, 8, &driver));
  ASSERT_TRUE(StandardDecode(1, ColorRange::Limited, 8, &stream));
  for (const Vec3& code : ClipCodes(1, ColorRange::Limited, 8)) {
    samples.push_back({code, Apply(driver, code), true});
  }
  const ExternalPlan plan = PlanDriverRgb(samples, 1, ColorRange::Limited, 8);
  ASSERT_EQ(plan.mode, ExternalMode::DriverUndo) << plan.why;
  const Vec3 code = {100, 140, 110};
  const Vec3 back = Apply(plan.streamDecode, Apply(plan.driverToCodes, Apply(driver, code)));
  const Vec3 undo = Apply(AffineMap{plan.undo, plan.undoBias}, Apply(driver, code));
  for (int k = 0; k < 3; ++k) {
    EXPECT_NEAR(back[k], undo[k], 1e-9);
    EXPECT_NEAR(back[k], Apply(stream, code)[k], 1e-9);
  }
}

}  // namespace
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
