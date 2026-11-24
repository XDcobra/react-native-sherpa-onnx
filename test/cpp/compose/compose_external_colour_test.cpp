// G3: the SurfaceTexture colour probe maths (compose/ExternalColour.h) and the
// crop-shrink removal. Synthetic drivers stand in for the measured ones: the
// emulator's (BT.601 whatever the tag), the MediaTek phone's (the stream's own
// matrix, unclamped), a clamping one, a tone-mapping one, 8-bit-only ones.

#include <cmath>
#include <functional>
#include <vector>

#include <gtest/gtest.h>

#include "compose/ExternalColour.h"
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

}  // namespace
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
