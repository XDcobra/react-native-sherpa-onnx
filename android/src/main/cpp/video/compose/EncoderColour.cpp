#include "compose/EncoderColour.h"

#include <algorithm>
#include <cmath>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

/** RGB in 10 % steps, the part of the cube every standard maps inside its code range. */
std::vector<Vec3> MidGamutRgb() {
  std::vector<Vec3> out;
  for (int r = 2; r <= 8; r += 2) {
    for (int g = 2; g <= 8; g += 2) {
      for (int b = 2; b <= 8; b += 2) {
        out.push_back({r / 10.0, g / 10.0, b / 10.0});
      }
    }
  }
  return out;
}

double MaxDiff(const Vec3& a, const Vec3& b) {
  double e = 0;
  for (int k = 0; k < 3; ++k) e = std::max(e, std::fabs(a[k] - b[k]));
  return e;
}

Vec3 Clamp01(const Vec3& v) {
  return {std::clamp(v[0], 0.0, 1.0), std::clamp(v[1], 0.0, 1.0), std::clamp(v[2], 0.0, 1.0)};
}

}  // namespace

std::vector<EncoderPatch> EncoderProbePatches() {
  return {
      // Mid-gamut: span the RGB cube without touching its faces.
      {{0.50, 0.50, 0.50}, true},
      {{0.25, 0.25, 0.25}, true},
      {{0.75, 0.75, 0.75}, true},
      {{0.70, 0.30, 0.30}, true},
      {{0.30, 0.70, 0.30}, true},
      {{0.30, 0.30, 0.70}, true},
      {{0.70, 0.70, 0.30}, true},
      {{0.30, 0.70, 0.70}, true},
      {{0.70, 0.30, 0.70}, true},
      {{0.60, 0.45, 0.20}, true},
      // Checks: 75 % bars and the ends of the grey ramp.
      {{0.75, 0.00, 0.00}, false},
      {{0.00, 0.75, 0.00}, false},
      {{0.00, 0.00, 0.75}, false},
      {{0.75, 0.75, 0.00}, false},
      {{0.05, 0.05, 0.05}, false},
      {{0.95, 0.95, 0.95}, false},
  };
}

bool StandardEncode(int matrix, ColorRange range, int bitDepth, AffineMap* out) {
  AffineMap dec;
  if (!StandardDecode(matrix, range, bitDepth, &dec)) return false;
  *out = Inverse(dec);
  return true;
}

bool FitEncoder(const std::vector<EncoderPatch>& patches, const std::vector<Vec3>& codes,
                AffineMap* out, double* rmsCodes) {
  if (patches.size() != codes.size()) return false;
  std::vector<ProbeSample> samples;
  for (size_t i = 0; i < patches.size(); ++i) {
    ProbeSample s;
    s.code = patches[i].rgb;  // the fit's input: RGB
    s.value = codes[i];       // its output: codes
    s.fit = patches[i].fit;
    samples.push_back(s);
  }
  return FitAffine(samples, out, rmsCodes);
}

EncoderMatch ClassifyEncoder(const AffineMap& measured, int bitDepth) {
  EncoderMatch best;
  const std::vector<Vec3> rgb = MidGamutRgb();
  for (int matrix : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
      AffineMap s;
      if (!StandardEncode(matrix, range, bitDepth, &s)) continue;
      double err = 0;
      for (const Vec3& c : rgb) err = std::max(err, MaxDiff(Apply(measured, c), Apply(s, c)));
      if (err < best.errorCodes) {
        best.errorCodes = err;
        best.matrix = matrix;
        best.range = range;
      }
    }
  }
  return best;
}

Vec3 PredictEncodedCodes(const AffineMap& codec, const AffineMap& comp, const Vec3& rgb) {
  return Apply(codec, Clamp01(Apply(comp, rgb)));
}

EncoderCompensation PlanEncoderCompensation(const std::vector<EncoderPatch>& patches,
                                            const std::vector<Vec3>& codes,
                                            const OutputColor& declared,
                                            const EncoderTolerance& tol) {
  EncoderCompensation plan;
  plan.map.m = Identity3();
  AffineMap codec;
  if (!FitEncoder(patches, codes, &codec, &plan.fitRmsCodes)) {
    plan.why = "probe fit failed (too few patches)";
    return plan;
  }
  plan.codec = ClassifyEncoder(codec, declared.bitDepth);
  plan.standard = plan.codec.errorCodes <= tol.classifyCodes;
  if (plan.fitRmsCodes > tol.fitRmsCodes) {
    plan.why = "the encoder's conversion is not affine (fit rms " +
               std::to_string(plan.fitRmsCodes) + " codes)";
    return plan;
  }
  plan.affine = true;
  AffineMap want;
  if (!StandardEncode(declared.matrix, declared.range, declared.bitDepth, &want)) {
    plan.why = "unsupported declared matrix " + std::to_string(declared.matrix);
    return plan;
  }
  double toDeclared = 0;
  for (const Vec3& c : MidGamutRgb()) {
    toDeclared = std::max(toDeclared, MaxDiff(Apply(codec, c), Apply(want, c)));
  }
  plan.identity = toDeclared <= tol.matchCodes;
  if (!plan.identity) {
    plan.map = Compose(Inverse(codec), want);  // rgb' = C^-1(D(rgb))
  }
  double linearity = 0;
  for (size_t i = 0; i < patches.size(); ++i) {
    const Vec3& rgb = patches[i].rgb;
    const Vec3 c = Apply(plan.map, rgb);
    for (int k = 0; k < 3; ++k) {
      plan.maxOutOfRange = std::max(plan.maxOutOfRange, std::max(-c[k], c[k] - 1.0));
    }
    if (patches[i].fit) continue;
    // The measured check codes against the fitted model: a converter that
    // clamps or bends its saturated colours is not what the fit says.
    linearity = std::max(linearity, MaxDiff(codes[i], Apply(codec, rgb)));
    // What the compensated (and by the surface clamped) RGB gives against the
    // declared codes. As is, that is the measurement itself.
    const double model =
        plan.identity ? MaxDiff(codes[i], Apply(want, rgb))
                      : MaxDiff(PredictEncodedCodes(codec, plan.map, rgb), Apply(want, rgb));
    plan.checkErrorCodes = std::max(plan.checkErrorCodes, model);
  }
  plan.maxOutOfRange = std::max(0.0, plan.maxOutOfRange);
  if (linearity > tol.linearityCodes) {
    plan.why = "check patches off the fitted conversion by " + std::to_string(linearity) +
               " codes (the converter clamps or bends saturated colours)";
    return plan;
  }
  plan.exact = plan.checkErrorCodes <= tol.checkCodes;
  plan.ok = true;
  plan.why = plan.identity ? "codec converts as declared"
             : plan.exact  ? "to_output pre-compensates the codec"
                           : "to_output pre-compensates mid-gamut colours; saturated ones clip "
                             "(declare the codec's own conversion instead)";
  return plan;
}

namespace {

bool SameMatrix(int a, int b) {
  auto norm = [](int m) { return m == h273::kMatrixBt470bg ? h273::kMatrixBt601 : m; };
  return norm(a) == norm(b);
}

}  // namespace

SurfaceOutputPlan PlanSurfaceOutput(const EncoderCompensation& probe, const OutputColor& declared) {
  SurfaceOutputPlan plan;
  plan.output = declared;
  plan.compensation.m = Identity3();
  plan.trusted = probe.affine && (probe.standard || probe.ok);
  if (!plan.trusted) {
    plan.why = "probe not trusted (" + probe.why + "): written as declared";
    return plan;
  }
  if (probe.standard) {
    if (SameMatrix(probe.codec.matrix, declared.matrix) && probe.codec.range == declared.range) {
      plan.why = "the codec converts as declared";
      return plan;
    }
    plan.output.matrix = probe.codec.matrix;
    plan.output.range = probe.codec.range;
    if (probe.codec.matrix == h273::kMatrixBt601) {
      plan.output.primaries = h273::kPrimariesBt601_525;
      plan.output.transfer = h273::kTransferBt601;
    } else if (probe.codec.matrix == h273::kMatrixBt709) {
      plan.output.primaries = h273::kPrimariesBt709;
      plan.output.transfer = h273::kTransferBt709;
    } else if (probe.codec.matrix == h273::kMatrixBt2020Ncl) {
      plan.output.primaries = h273::kPrimariesBt2020;
    }
    plan.output.tag.matrix = plan.output.matrix;
    plan.output.tag.primaries = plan.output.primaries;
    plan.output.tag.transfer = plan.output.transfer;
    plan.output.tag.range = plan.output.range == ColorRange::Full ? 2 : 1;
    plan.retagged = true;
    plan.why = "declared as the codec converts";
    return plan;
  }
  if (probe.ok && probe.exact && !probe.identity) {
    plan.compensation = probe.map;
    plan.why = "to_output compensates the codec's (non-standard) conversion";
    return plan;
  }
  plan.trusted = false;
  plan.why = "non-standard conversion a compensation cannot reach: written as declared";
  return plan;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
