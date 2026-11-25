#include "compose/ExternalColour.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

double Clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

/** Solves the 4x4 system `a * x = b` in place (partial pivoting). */
bool Solve4(double a[4][4], double b[4], double x[4]) {
  int idx[4] = {0, 1, 2, 3};
  for (int col = 0; col < 4; ++col) {
    int pivot = col;
    for (int r = col + 1; r < 4; ++r) {
      if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
    }
    if (std::fabs(a[pivot][col]) < 1e-12) return false;
    if (pivot != col) {
      for (int c = 0; c < 4; ++c) std::swap(a[pivot][c], a[col][c]);
      std::swap(b[pivot], b[col]);
    }
    for (int r = col + 1; r < 4; ++r) {
      const double f = a[r][col] / a[col][col];
      for (int c = col; c < 4; ++c) a[r][c] -= f * a[col][c];
      b[r] -= f * b[col];
    }
  }
  for (int r = 3; r >= 0; --r) {
    double s = b[r];
    for (int c = r + 1; c < 4; ++c) s -= a[r][c] * x[c];
    x[r] = s / a[r][r];
  }
  (void)idx;
  return true;
}

/** Same luma coefficients (BT.601 has two H.273 codes, BT.2020 NCL / CL too). */
bool SameMatrix(int a, int b) {
  LumaCoeffs ka, kb;
  if (!CoeffsForMatrix(a, &ka) || !CoeffsForMatrix(b, &kb)) return false;
  return std::fabs(ka.kr - kb.kr) < 1e-9 && std::fabs(ka.kb - kb.kb) < 1e-9;
}

/** Codes of the mid-gamut patches (the probe's fit set) in both ranges. */
std::vector<Vec3> MidGamutCodes(int bitDepth) {
  static const double kFit[][3] = {{0.12, 0, 0},     {0.5, 0, 0},     {0.88, 0, 0},
                                   {0.5, -0.18, 0},  {0.5, 0.18, 0},  {0.5, 0, -0.18},
                                   {0.5, 0, 0.18},   {0.5, 0.18, 0.18}, {0.5, -0.18, -0.18}};
  std::vector<Vec3> out;
  for (ColorRange r : {ColorRange::Limited, ColorRange::Full}) {
    const CodeLevels l = LevelsFor(r, bitDepth);
    for (const auto& f : kFit) {
      out.push_back({l.black + f[0] * l.yRange, l.mid + f[1] * l.cRange, l.mid + f[2] * l.cRange});
    }
  }
  return out;
}

std::string Describe(const DriverMatch& m) {
  char buf[96];
  std::snprintf(buf, sizeof(buf), "matrix %d %s (off %.2f codes)", m.matrix,
                m.range == ColorRange::Full ? "full" : "limited", m.error * 255.0);
  return buf;
}

}  // namespace

Vec3 Apply(const AffineMap& a, const Vec3& code) {
  const Vec3 v = Multiply(a.m, code);
  return {v[0] + a.bias[0], v[1] + a.bias[1], v[2] + a.bias[2]};
}

AffineMap Inverse(const AffineMap& a) {
  AffineMap r;
  r.m = compose::Inverse(a.m);
  const Vec3 b = Multiply(r.m, a.bias);
  r.bias = {-b[0], -b[1], -b[2]};
  return r;
}

AffineMap Compose(const AffineMap& outer, const AffineMap& inner) {
  AffineMap r;
  r.m = Multiply(outer.m, inner.m);
  r.bias = Apply(outer, inner.bias);
  return r;
}

bool StandardDecode(int matrix, ColorRange range, int bitDepth, AffineMap* out) {
  YuvPlaneFormat f;
  f.matrix = matrix;
  f.range = range;
  f.bitDepth = bitDepth;
  YuvToRgbParams p;
  if (!MakeYuvToRgb(f, &p)) return false;
  const CodeLevels l = LevelsFor(range, bitDepth);
  const Vec3 s = {1.0 / l.yRange, 1.0 / l.cRange, 1.0 / l.cRange};
  const Vec3 o = {-l.black / l.yRange, -l.mid / l.cRange, -l.mid / l.cRange};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) out->m[r * 3 + c] = p.m[r * 3 + c] * s[c];
  }
  out->bias = Multiply(p.m, o);
  return true;
}

bool FitAffine(const std::vector<ProbeSample>& samples, AffineMap* out, double* rms) {
  int n = 0;
  for (const auto& s : samples) n += s.fit ? 1 : 0;
  if (n < 4) return false;
  for (int ch = 0; ch < 3; ++ch) {
    double a[4][4] = {};
    double b[4] = {};
    for (const auto& s : samples) {
      if (!s.fit) continue;
      const double x[4] = {s.code[0], s.code[1], s.code[2], 1.0};
      for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) a[i][j] += x[i] * x[j];
        b[i] += x[i] * s.value[ch];
      }
    }
    double w[4];
    if (!Solve4(a, b, w)) return false;
    for (int c = 0; c < 3; ++c) out->m[ch * 3 + c] = w[c];
    out->bias[ch] = w[3];
  }
  double sum = 0;
  int count = 0;
  for (const auto& s : samples) {
    if (!s.fit) continue;
    const Vec3 v = Apply(*out, s.code);
    for (int c = 0; c < 3; ++c) {
      sum += (v[c] - s.value[c]) * (v[c] - s.value[c]);
      ++count;
    }
  }
  if (rms) *rms = std::sqrt(sum / count);
  return true;
}

DriverMatch ClassifyDriver(const AffineMap& d, int bitDepth) {
  DriverMatch best;
  best.error = 1e9;
  const std::vector<Vec3> codes = MidGamutCodes(bitDepth);
  for (int matrix : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
      AffineMap s;
      if (!StandardDecode(matrix, range, bitDepth, &s)) continue;
      double err = 0;
      for (const Vec3& c : codes) {
        const Vec3 a = Apply(d, c);
        const Vec3 b = Apply(s, c);
        for (int k = 0; k < 3; ++k) err = std::max(err, std::fabs(a[k] - b[k]));
      }
      if (err < best.error) {
        best.error = err;
        best.matrix = matrix;
        best.range = range;
      }
    }
  }
  return best;
}

const char* ExternalModeName(ExternalMode mode) {
  switch (mode) {
    case ExternalMode::DriverAsIs:
      return "driver";
    case ExternalMode::DriverUndo:
      return "driver-undo";
    case ExternalMode::YuvTarget:
      return "yuv-target";
    case ExternalMode::Upload:
    default:
      return "upload";
  }
}

ExternalPlan PlanDriverRgb(const std::vector<ProbeSample>& samples, int streamMatrix,
                           ColorRange streamRange, int bitDepth, const ProbeTolerance& tol) {
  ExternalPlan plan;
  AffineMap stream;
  if (!StandardDecode(streamMatrix, streamRange, bitDepth, &stream)) {
    plan.why = "unknown stream matrix " + std::to_string(streamMatrix);
    return plan;
  }
  AffineMap measured;
  if (!FitAffine(samples, &measured, &plan.fitRms)) {
    plan.why = "fit failed";
    return plan;
  }
  const double rmsBound = bitDepth > 8 ? tol.fitRmsTenBit : tol.fitRms;
  if (plan.fitRms > rmsBound) {
    plan.why = bitDepth > 8 ? "driver RGB does not keep 10 bits" : "driver response is not affine";
    return plan;
  }
  plan.driver = ClassifyDriver(measured, bitDepth);
  // Undo with the exact standard when the response is one, else the fit.
  AffineMap driver = measured;
  if (plan.driver.error <= tol.match) {
    StandardDecode(plan.driver.matrix, plan.driver.range, bitDepth, &driver);
  }
  const bool same = plan.driver.error <= tol.match && SameMatrix(plan.driver.matrix, streamMatrix) &&
                    plan.driver.range == streamRange;
  AffineMap undo;
  undo.m = Identity3();
  if (!same) {
    // A driver whose colour map cannot be inverted (a grey-only output, a
    // channel dropped) has no undo: its inverse would be NaN, which no check
    // below would catch.
    const Mat3& d = driver.m;
    const double det = d[0] * (d[4] * d[8] - d[5] * d[7]) - d[1] * (d[3] * d[8] - d[5] * d[6]) +
                       d[2] * (d[3] * d[7] - d[4] * d[6]);
    double big = 0;
    for (double v : d) big = std::max(big, std::fabs(v));
    // Relative to the map's own scale (its entries are per code, about 1/219).
    if (!std::isfinite(det) || !(big > 0) || std::fabs(det) < 1e-9 * big * big * big) {
      plan.why = "driver colour map is singular: it cannot be undone";
      return plan;
    }
    undo = Compose(stream, Inverse(driver));
  }
  // Every patch, the saturated check bars included, must come back.
  for (const auto& s : samples) {
    const Vec3 got = Apply(undo, s.value);
    const Vec3 want = Apply(stream, s.code);
    for (int k = 0; k < 3; ++k) {
      plan.checkError = std::max(plan.checkError, std::fabs(Clamp01(got[k]) - Clamp01(want[k])));
    }
  }
  if (plan.checkError > tol.check) {
    plan.why = "driver " + Describe(plan.driver) + ": saturated colours do not come back";
    return plan;
  }
  plan.mode = same ? ExternalMode::DriverAsIs : ExternalMode::DriverUndo;
  plan.undo = undo.m;
  plan.undoBias = undo.bias;
  plan.driverToCodes = Inverse(driver);
  plan.streamDecode = stream;
  plan.why = "driver " + Describe(plan.driver);
  return plan;
}

ExternalPlan PlanYuvTarget(const std::vector<ProbeSample>& samples, int streamMatrix,
                           ColorRange streamRange, int bitDepth, const ProbeTolerance& tol) {
  ExternalPlan plan;
  AffineMap stream;
  if (!StandardDecode(streamMatrix, streamRange, bitDepth, &stream)) {
    plan.why = "unknown stream matrix " + std::to_string(streamMatrix);
    return plan;
  }
  if (samples.size() < 3) {
    plan.why = "too few samples";
    return plan;
  }
  // Per channel: sample = a * code + b.
  double a[3], b[3];
  double sum = 0;
  int count = 0;
  for (int ch = 0; ch < 3; ++ch) {
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double n = static_cast<double>(samples.size());
    for (const auto& s : samples) {
      sx += s.code[ch];
      sy += s.value[ch];
      sxx += s.code[ch] * s.code[ch];
      sxy += s.code[ch] * s.value[ch];
    }
    const double den = n * sxx - sx * sx;
    if (std::fabs(den) < 1e-12) {
      plan.why = "no spread in channel " + std::to_string(ch);
      return plan;
    }
    a[ch] = (n * sxy - sx * sy) / den;
    b[ch] = (sy - a[ch] * sx) / n;
    if (a[ch] <= 0) {
      plan.why = "channel " + std::to_string(ch) + " is not increasing";
      return plan;
    }
    for (const auto& s : samples) {
      const double e = a[ch] * s.code[ch] + b[ch] - s.value[ch];
      sum += e * e;
      ++count;
    }
  }
  // Residual relative to the sample span of the full code range (0..1).
  const double codeMax = std::ldexp(1.0, bitDepth) - 1.0;
  plan.fitRms = std::sqrt(sum / count) / (a[0] * codeMax);
  const double rmsBound = bitDepth > 8 ? tol.fitRmsTenBit : tol.fitRms;
  if (plan.fitRms > rmsBound) {
    plan.why = bitDepth > 8 ? "raw samples do not keep 10 bits" : "raw samples are not linear";
    return plan;
  }
  YuvPlaneFormat f;
  f.matrix = streamMatrix;
  f.range = streamRange;
  f.bitDepth = bitDepth;
  YuvToRgbParams p;
  MakeYuvToRgb(f, &p);
  const CodeLevels l = LevelsFor(streamRange, bitDepth);
  const double span[3] = {l.yRange, l.cRange, l.cRange};
  const double zero[3] = {l.black, l.mid, l.mid};
  for (int ch = 0; ch < 3; ++ch) {
    // code = (sample - b) / a; yuv = (code - zero) / span.
    p.scale[ch] = 1.0 / (a[ch] * span[ch]);
    p.bias[ch] = (-b[ch] / a[ch] - zero[ch]) / span[ch];
  }
  p.chromaOffset = {0, 0};
  for (const auto& s : samples) {
    const Vec3 got = EvaluateYuvToRgb(p, s.value);
    const Vec3 want = Apply(stream, s.code);
    for (int k = 0; k < 3; ++k) {
      plan.checkError = std::max(plan.checkError, std::fabs(got[k] - Clamp01(want[k])));
    }
  }
  if (plan.checkError > tol.check) {
    plan.why = "raw samples do not reproduce the stream";
    return plan;
  }
  plan.mode = ExternalMode::YuvTarget;
  plan.yuv = p;
  plan.sampleScale = {a[0], a[1], a[2]};
  plan.sampleOffset = {b[0], b[1], b[2]};
  char buf[96];
  std::snprintf(buf, sizeof(buf), "raw samples: code x %.6f %+.6f", a[0], b[0]);
  plan.why = buf;
  return plan;
}

void SurfaceTextureTransformForCrop(int bufferWidth, int bufferHeight, int cropWidth,
                                    int cropHeight, float shrink, float out[16]) {
  // GLConsumer::computeTransformMatrix for a crop at the buffer origin and no
  // buffer transform, followed by its vertical flip.
  float tx = 0, ty = 0, sx = 1, sy = 1;
  if (cropWidth < bufferWidth) {
    tx = shrink / static_cast<float>(bufferWidth);
    sx = (static_cast<float>(cropWidth) - 2.0f * shrink) / static_cast<float>(bufferWidth);
  }
  if (cropHeight < bufferHeight) {
    ty = (static_cast<float>(bufferHeight - cropHeight) + shrink) / static_cast<float>(bufferHeight);
    sy = (static_cast<float>(cropHeight) - 2.0f * shrink) / static_cast<float>(bufferHeight);
  }
  const float m[16] = {sx, 0, 0, 0, 0, -sy, 0, 0, 0, 0, 1, 0, tx, 1.0f - ty, 0, 1};
  for (int i = 0; i < 16; ++i) out[i] = m[i];
}

bool RemoveCropShrink(const float in[16], int visibleWidth, int visibleHeight, float out[16]) {
  for (int i = 0; i < 16; ++i) out[i] = in[i];
  const int offAxis[] = {1, 2, 3, 4, 6, 7, 8, 9, 11, 14};
  for (int i : offAxis) {
    if (std::fabs(in[i]) > 1e-6f) return false;
  }
  if (std::fabs(in[10] - 1) > 1e-6f || std::fabs(in[15] - 1) > 1e-6f || visibleWidth <= 0 ||
      visibleHeight <= 0) {
    return false;
  }
  auto plausible = [](double buffer, double shrink, int visible) {
    const bool shrinkOk = std::fabs(shrink - 0.5) < 0.02 || std::fabs(shrink - 1.0) < 0.02;
    return shrinkOk && buffer > visible + 0.5 && buffer < 2.0 * visible + 64;
  };
  bool changed = false;
  float res[16];
  for (int i = 0; i < 16; ++i) res[i] = in[i];
  // x: s' = sx * s + tx with sx = (V - 2s) / B, tx = s / B.
  const double sx = in[0], tx = in[12];
  if (std::fabs(sx - 1) > 1e-6 || std::fabs(tx) > 1e-6) {
    if (sx <= 0) return false;
    const double b = visibleWidth / (sx + 2 * tx);
    const double s = tx * b;
    if (!plausible(b, s, visibleWidth)) return false;
    res[0] = static_cast<float>(visibleWidth / b);
    res[12] = 0;
    changed = true;
  }
  // y, flipped (the platform's case): t' = 1 - (sy * t + ty).
  if (in[5] < 0) {
    const double sy = -in[5], m13 = in[13];
    if (std::fabs(sy - 1) > 1e-6 || std::fabs(m13 - 1) > 1e-6) {
      const double b = visibleHeight / (2 * m13 - sy);
      const double s = (m13 - sy) * b;
      if (!plausible(b, s, visibleHeight)) return false;
      res[5] = static_cast<float>(-visibleHeight / b);
      res[13] = static_cast<float>(visibleHeight / b);
      changed = true;
    }
  } else {
    const double sy = in[5], ty = in[13];
    if (std::fabs(sy - 1) > 1e-6 || std::fabs(ty) > 1e-6) {
      const double b = visibleHeight / (2 - 2 * ty - sy);
      const double s = (visibleHeight - sy * b) / 2;
      if (!plausible(b, s, visibleHeight)) return false;
      res[5] = static_cast<float>(visibleHeight / b);
      res[13] = static_cast<float>((b - visibleHeight) / b);
      changed = true;
    }
  }
  for (int i = 0; i < 16; ++i) out[i] = res[i];
  return changed;
}

double BilinearEdgeModel(double pixelCentre, int edge, double siting) {
  // Chroma texel J - 1 (value 0) sits at 2(J - 1) + 0.5 + s, texel J (1) at 2J + 0.5 + s.
  const double before = static_cast<double>(edge) - 1.5 + siting;
  return std::clamp((pixelCentre - before) / 2.0, 0.0, 1.0);
}

ChromaPhase FitChromaPhase(const std::vector<ChromaEdgeProfile>& profiles, double targetSiting,
                           double minStep, double maxRms) {
  ChromaPhase out;
  std::vector<const ChromaEdgeProfile*> used;
  double weight = 0;
  for (const auto& p : profiles) {
    const double step = p.farValue - p.nearValue;
    if (std::fabs(step) < minStep || p.values.empty() || (p.edge & 1) != 0) continue;
    used.push_back(&p);
    weight += step * step * static_cast<double>(p.values.size());
  }
  out.edges = static_cast<int>(used.size());
  if (used.empty()) {
    out.why = "no chroma edge in the probe clip";
    return out;
  }
  auto cost = [&](double s) {
    double e = 0;
    for (const auto* p : used) {
      const double step = p->farValue - p->nearValue;
      for (size_t i = 0; i < p->values.size(); ++i) {
        const double centre = static_cast<double>(p->first + static_cast<int>(i)) + 0.5;
        const double model = p->nearValue + step * BilinearEdgeModel(centre, p->edge, s);
        const double d = p->values[i] - model;
        e += d * d;
      }
    }
    return e;
  };
  // Coarse grid over a chroma texel either way, then a finer one around the best.
  double best = 0;
  double bestCost = cost(0);
  for (double s = -1.5; s <= 1.5 + 1e-9; s += 1.0 / 64) {
    const double c = cost(s);
    if (c < bestCost) {
      bestCost = c;
      best = s;
    }
  }
  const double lo = best - 1.0 / 64;
  for (double s = lo; s <= lo + 2.0 / 64 + 1e-12; s += 1.0 / 1024) {
    const double c = cost(s);
    if (c < bestCost) {
      bestCost = c;
      best = s;
    }
  }
  out.siting = best;
  out.rms = std::sqrt(bestCost / weight);
  char buf[128];
  if (out.rms > maxRms) {
    std::snprintf(buf, sizeof(buf), "not a bilinear reconstruction (fit %.3f at siting %.3f px)",
                  out.rms, best);
    out.why = buf;
    return out;
  }
  out.measured = true;
  out.shift = best - targetSiting;
  std::snprintf(buf, sizeof(buf), "siting %.3f px, shift %+.3f px over %d edges (fit %.3f)", best,
                out.shift, out.edges, out.rms);
  out.why = buf;
  return out;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
