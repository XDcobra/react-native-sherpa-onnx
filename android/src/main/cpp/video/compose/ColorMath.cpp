#include "compose/ColorMath.h"

#include <algorithm>
#include <cmath>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

// ST 2084 / BT.2100 table 4.
constexpr double kPqM1 = 2610.0 / 16384.0;
constexpr double kPqM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kPqC1 = 3424.0 / 4096.0;
constexpr double kPqC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kPqC3 = 2392.0 / 4096.0 * 32.0;

// BT.2100 table 5.
constexpr double kHlgA = 0.17883277;
constexpr double kHlgB = 0.28466892;  // 1 - 4a
constexpr double kHlgC = 0.55991073;  // 0.5 - a ln(4a)

// BT.2100 luma weights (the HLG OOTF uses them for Ys / Yd).
constexpr double kLumR2020 = 0.2627;
constexpr double kLumG2020 = 0.6780;
constexpr double kLumB2020 = 0.0593;

double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

}  // namespace

// --- Matrices ---------------------------------------------------------------

Mat3 Identity3() { return {1, 0, 0, 0, 1, 0, 0, 0, 1}; }

Mat3 Multiply(const Mat3& a, const Mat3& b) {
  Mat3 o{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      double s = 0;
      for (int k = 0; k < 3; ++k) {
        s += a[r * 3 + k] * b[k * 3 + c];
      }
      o[r * 3 + c] = s;
    }
  }
  return o;
}

Vec3 Multiply(const Mat3& m, const Vec3& v) {
  return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
          m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
          m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

Mat3 Inverse(const Mat3& m) {
  const double a = m[0], b = m[1], c = m[2];
  const double d = m[3], e = m[4], f = m[5];
  const double g = m[6], h = m[7], i = m[8];
  const double A = e * i - f * h;
  const double B = -(d * i - f * g);
  const double C = d * h - e * g;
  const double det = a * A + b * B + c * C;
  const double k = 1.0 / det;
  return {A * k, -(b * i - c * h) * k, (b * f - c * e) * k,
          B * k, (a * i - c * g) * k,  -(a * f - c * d) * k,
          C * k, -(a * h - b * g) * k, (a * e - b * d) * k};
}

bool IsIdentity(const Mat3& m, double tolerance) {
  const Mat3 id = Identity3();
  for (int i = 0; i < 9; ++i) {
    if (std::fabs(m[i] - id[i]) > tolerance) {
      return false;
    }
  }
  return true;
}

// --- Transfer functions -------------------------------------------------------

double Bt709Oetf(double l) {
  l = std::max(l, 0.0);
  return l < 0.018 ? 4.5 * l : 1.099 * std::pow(l, 0.45) - 0.099;
}

double Bt709InverseOetf(double v) {
  v = std::max(v, 0.0);
  return v < 0.081 ? v / 4.5 : std::pow((v + 0.099) / 1.099, 1.0 / 0.45);
}

double Bt1886Eotf(double v) { return std::pow(std::max(v, 0.0), 2.4); }

double Bt1886InverseEotf(double l) { return std::pow(std::max(l, 0.0), 1.0 / 2.4); }

double SrgbEotf(double v) {
  v = std::max(v, 0.0);
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double SrgbInverseEotf(double l) {
  l = std::max(l, 0.0);
  return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
}

double PqEotf(double e) {
  const double p = std::pow(Clamp01(e), 1.0 / kPqM2);
  const double num = std::max(p - kPqC1, 0.0);
  const double den = kPqC2 - kPqC3 * p;
  return 10000.0 * std::pow(num / den, 1.0 / kPqM1);
}

double PqInverseEotf(double nits) {
  const double y = std::pow(std::clamp(nits / 10000.0, 0.0, 1.0), kPqM1);
  return std::pow((kPqC1 + kPqC2 * y) / (1.0 + kPqC3 * y), kPqM2);
}

double HlgOetf(double e) {
  e = std::max(e, 0.0);
  return e <= 1.0 / 12.0 ? std::sqrt(3.0 * e)
                         : kHlgA * std::log(12.0 * e - kHlgB) + kHlgC;
}

double HlgInverseOetf(double v) {
  v = std::max(v, 0.0);
  return v <= 0.5 ? v * v / 3.0 : (std::exp((v - kHlgC) / kHlgA) + kHlgB) / 12.0;
}

double HlgSystemGamma(double peakNits) {
  return 1.2 + 0.42 * std::log10(peakNits / 1000.0);
}

Vec3 HlgOotf(const Vec3& e, double peakNits) {
  const double gamma = HlgSystemGamma(peakNits);
  const double ys = kLumR2020 * e[0] + kLumG2020 * e[1] + kLumB2020 * e[2];
  const double k = ys > 0 ? peakNits * std::pow(ys, gamma - 1.0) : 0.0;
  return {k * e[0], k * e[1], k * e[2]};
}

Vec3 HlgInverseOotf(const Vec3& fd, double peakNits) {
  const double gamma = HlgSystemGamma(peakNits);
  const double yd = kLumR2020 * fd[0] + kLumG2020 * fd[1] + kLumB2020 * fd[2];
  if (yd <= 0) {
    return {0, 0, 0};
  }
  const double k = std::pow(yd / peakNits, (1.0 - gamma) / gamma) / peakNits;
  return {k * fd[0], k * fd[1], k * fd[2]};
}

Vec3 HlgEotf(const Vec3& signal, double peakNits) {
  return HlgOotf({HlgInverseOetf(signal[0]), HlgInverseOetf(signal[1]),
                  HlgInverseOetf(signal[2])},
                 peakNits);
}

Vec3 HlgInverseEotf(const Vec3& displayNits, double peakNits) {
  const Vec3 e = HlgInverseOotf(displayNits, peakNits);
  return {HlgOetf(e[0]), HlgOetf(e[1]), HlgOetf(e[2])};
}

double Bt2390Eetf(double pqSignal, const EetfParams& p) {
  const double srcBlack = PqInverseEotf(p.sourceBlackNits);
  const double srcWhite = PqInverseEotf(p.sourcePeakNits);
  const double span = srcWhite - srcBlack;
  if (span <= 0) {
    return pqSignal;
  }
  // Normalised to the source's PQ range (BT.2390 eq. 4-6).
  const double e1 = std::clamp((pqSignal - srcBlack) / span, 0.0, 1.0);
  const double minLum = (PqInverseEotf(p.targetBlackNits) - srcBlack) / span;
  const double maxLum =
      std::min((PqInverseEotf(p.targetPeakNits) - srcBlack) / span, 1.0);
  const double ks = 1.5 * maxLum - 0.5;
  double e2 = e1;
  if (e1 >= ks && ks < 1.0) {
    // Hermite spline from (KS, KS) with slope 1 to (1, maxLum) with slope 0.
    const double t = (e1 - ks) / (1.0 - ks);
    const double t2 = t * t;
    const double t3 = t2 * t;
    e2 = (2 * t3 - 3 * t2 + 1) * ks + (t3 - 2 * t2 + t) * (1.0 - ks) +
         (-2 * t3 + 3 * t2) * maxLum;
  }
  // Black lift (eq. 7) towards the target black.
  const double e3 = e2 + minLum * std::pow(1.0 - e2, 4.0);
  return e3 * span + srcBlack;
}

double Bt2390EetfInverse(double pqOut, const EetfParams& p) {
  const double srcBlack = PqInverseEotf(p.sourceBlackNits);
  const double srcWhite = PqInverseEotf(p.sourcePeakNits);
  const double span = srcWhite - srcBlack;
  if (span <= 0) {
    return pqOut;
  }
  const double e2 = std::max((pqOut - srcBlack) / span, 0.0);
  const double maxLum =
      std::min((PqInverseEotf(p.targetPeakNits) - srcBlack) / span, 1.0);
  const double ks = 1.5 * maxLum - 0.5;
  if (e2 < ks || ks >= 1.0) {
    return e2 * span + srcBlack;
  }
  if (e2 >= maxLum) {
    return srcWhite;
  }
  // The spline over t in [0, 1] rises from KS to maxLum: bisection on t.
  double lo = 0.0;
  double hi = 1.0;
  for (int i = 0; i < kEetfInverseSteps; ++i) {
    const double t = 0.5 * (lo + hi);
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double v = (2 * t3 - 3 * t2 + 1) * ks + (t3 - 2 * t2 + t) * (1.0 - ks) +
                     (-2 * t3 + 3 * t2) * maxLum;
    if (v < e2) {
      lo = t;
    } else {
      hi = t;
    }
  }
  const double e1 = ks + 0.5 * (lo + hi) * (1.0 - ks);
  return e1 * span + srcBlack;
}

namespace {

Vec3 ScaleByMax(const Vec3& nits, double (*curve)(double, const EetfParams&),
                const EetfParams& p) {
  const double m = std::max({nits[0], nits[1], nits[2]});
  if (m <= 0) {
    return {std::max(nits[0], 0.0), std::max(nits[1], 0.0), std::max(nits[2], 0.0)};
  }
  const double mapped = PqEotf(curve(PqInverseEotf(m), p));
  const double k = mapped / m;
  return {nits[0] * k, nits[1] * k, nits[2] * k};
}

}  // namespace

Vec3 ToneMapMaxRgb(const Vec3& nits, const EetfParams& p) {
  return ScaleByMax(nits, Bt2390Eetf, p);
}

Vec3 InverseToneMapMaxRgb(const Vec3& nits, const EetfParams& p) {
  return ScaleByMax(nits, Bt2390EetfInverse, p);
}

// --- Log --------------------------------------------------------------------------

namespace {
// Apple Log Profile white paper (Apple, 2023). The PDF sits behind Apple's developer
// download; the constants here are those of colour-science 0.4.7 (which cites the
// white paper), pinned by its value 0.18 -> 0.48827245852686763.
constexpr double kAppleLogR0 = -0.05641088;
constexpr double kAppleLogRt = 0.01;
constexpr double kAppleLogC = 47.28711236;
constexpr double kAppleLogBeta = 0.00964052;
constexpr double kAppleLogGamma = 0.08550479;
constexpr double kAppleLogDelta = 0.69336945;
}  // namespace

double AppleLogEncode(double r) {
  if (r >= kAppleLogRt) {
    return kAppleLogGamma * std::log2(r + kAppleLogBeta) + kAppleLogDelta;
  }
  if (r >= kAppleLogR0) {
    return kAppleLogC * (r - kAppleLogR0) * (r - kAppleLogR0);
  }
  return 0.0;
}

double AppleLogDecode(double p) {
  const double pt = kAppleLogC * (kAppleLogRt - kAppleLogR0) * (kAppleLogRt - kAppleLogR0);
  if (p >= pt) {
    return std::exp2((p - kAppleLogDelta) / kAppleLogGamma) - kAppleLogBeta;
  }
  if (p >= 0.0) {
    return std::sqrt(p / kAppleLogC) + kAppleLogR0;
  }
  return kAppleLogR0;
}

double HlgReferenceSceneWhite() { return HlgInverseOetf(0.75); }

Vec3 AppleLogToDisplayNits(const Vec3& signal, double hlgPeakNits) {
  const double k = HlgReferenceSceneWhite();
  const Vec3 scene = {std::max(AppleLogDecode(signal[0]), 0.0) * k,
                      std::max(AppleLogDecode(signal[1]), 0.0) * k,
                      std::max(AppleLogDecode(signal[2]), 0.0) * k};
  return HlgOotf(scene, hlgPeakNits);
}

// --- Primaries ------------------------------------------------------------------

bool PrimariesChromaticities(int primaries, Chromaticities* out) {
  constexpr double kD65x = 0.3127;
  constexpr double kD65y = 0.3290;
  switch (primaries) {
    case h273::kPrimariesBt709:
      *out = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, kD65x, kD65y};
      return true;
    case h273::kPrimariesBt601_625:
      *out = {0.640, 0.330, 0.290, 0.600, 0.150, 0.060, kD65x, kD65y};
      return true;
    case h273::kPrimariesBt601_525:
    case h273::kPrimariesSmpte240:
      *out = {0.630, 0.340, 0.310, 0.595, 0.155, 0.070, kD65x, kD65y};
      return true;
    case h273::kPrimariesBt2020:
      *out = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, kD65x, kD65y};
      return true;
    case h273::kPrimariesP3D65:
      *out = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, kD65x, kD65y};
      return true;
    case h273::kPrimariesP3Dci:
      *out = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351};
      return true;
    default:
      return false;
  }
}

Mat3 RgbToXyz(const Chromaticities& c) {
  auto xyz = [](double x, double y) { return Vec3{x / y, 1.0, (1.0 - x - y) / y}; };
  const Vec3 r = xyz(c.rx, c.ry);
  const Vec3 g = xyz(c.gx, c.gy);
  const Vec3 b = xyz(c.bx, c.by);
  const Vec3 w = xyz(c.wx, c.wy);
  const Mat3 p = {r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]};
  // Scale each primary so that RGB (1, 1, 1) is the white point.
  const Vec3 s = Multiply(Inverse(p), w);
  return {p[0] * s[0], p[1] * s[1], p[2] * s[2], p[3] * s[0], p[4] * s[1],
          p[5] * s[2], p[6] * s[0], p[7] * s[1], p[8] * s[2]};
}

bool GamutMatrix(int fromPrimaries, int toPrimaries, Mat3* out) {
  Chromaticities from;
  Chromaticities to;
  if (!PrimariesChromaticities(fromPrimaries, &from) ||
      !PrimariesChromaticities(toPrimaries, &to)) {
    return false;
  }
  if (fromPrimaries == toPrimaries) {
    *out = Identity3();
    return true;
  }
  *out = Multiply(Inverse(RgbToXyz(to)), RgbToXyz(from));
  return true;
}

bool SameGamutClass(int a, int b) {
  auto bt709Class = [](int p) {
    return p == h273::kPrimariesBt709 || p == h273::kPrimariesBt601_625 ||
           p == h273::kPrimariesBt601_525 || p == h273::kUnspecified;
  };
  return a == b || (bt709Class(a) && bt709Class(b));
}

Vec3 CompressToGamut(const Vec3& l, const LumaCoeffs& t) {
  const double y = t.kr * l[0] + t.kg() * l[1] + t.kb * l[2];
  if (y <= 0) {
    return {0, 0, 0};
  }
  const double reach = std::max({(y - l[0]) / y, (y - l[1]) / y, (y - l[2]) / y});
  if (reach <= 1.0) {
    return l;
  }
  const double s = 1.0 / reach;
  return {std::max(y - (y - l[0]) * s, 0.0), std::max(y - (y - l[1]) * s, 0.0),
          std::max(y - (y - l[2]) * s, 0.0)};
}

LumaCoeffs LumaOfPrimaries(int primaries) {
  Chromaticities c;
  if (!PrimariesChromaticities(primaries, &c)) {
    PrimariesChromaticities(h273::kPrimariesBt709, &c);
  }
  const Mat3 m = RgbToXyz(c);
  return {m[3], m[5]};
}

// --- YUV <-> RGB -------------------------------------------------------------------

bool CoeffsForMatrix(int matrix, LumaCoeffs* out) {
  switch (matrix) {
    case h273::kMatrixBt709:
      *out = {0.2126, 0.0722};
      return true;
    case h273::kMatrixBt470bg:
    case h273::kMatrixBt601:
      *out = {0.299, 0.114};
      return true;
    case h273::kMatrixSmpte240:
      *out = {0.212, 0.087};
      return true;
    case h273::kMatrixBt2020Ncl:
    case h273::kMatrixBt2020Cl:  // the non-constant-luminance form only
      *out = {0.2627, 0.0593};
      return true;
    default:
      return false;
  }
}

int MatrixCode(ColorMatrix m) {
  switch (m) {
    case ColorMatrix::Bt709:
      return h273::kMatrixBt709;
    case ColorMatrix::Bt2020:
      return h273::kMatrixBt2020Ncl;
    case ColorMatrix::Bt601:
    default:
      return h273::kMatrixBt601;
  }
}

LumaCoeffs CoeffsFor(ColorMatrix m) {
  LumaCoeffs c;
  CoeffsForMatrix(MatrixCode(m), &c);
  return c;
}

double CodeScale(PlaneLayout layout, int bitDepth) {
  switch (layout) {
    case PlaneLayout::Msb16:
      return 65535.0 / std::ldexp(1.0, 16 - bitDepth);
    case PlaneLayout::Lsb16:
      return 65535.0;
    case PlaneLayout::Unorm8:
    default:
      return 255.0;
  }
}

CodeLevels LevelsFor(ColorRange range, int bitDepth) {
  const double k = std::ldexp(1.0, bitDepth - 8);
  const double mid = std::ldexp(1.0, bitDepth - 1);
  if (range == ColorRange::Full) {
    const double max = std::ldexp(1.0, bitDepth) - 1.0;
    return {0.0, max, mid, max};
  }
  return {16.0 * k, 219.0 * k, mid, 224.0 * k};
}

std::array<double, 2> ChromaOffsetTexels(ChromaSiting siting) {
  switch (siting) {
    case ChromaSiting::Center:
      return {0.0, 0.0};
    case ChromaSiting::TopLeft:
      return {0.25, 0.25};
    case ChromaSiting::Top:
      return {0.0, 0.25};
    case ChromaSiting::BottomLeft:
      return {0.25, -0.25};
    case ChromaSiting::Bottom:
      return {0.0, -0.25};
    case ChromaSiting::Left:
    default:
      return {0.25, 0.0};
  }
}

bool MakeYuvToRgb(const YuvPlaneFormat& f, YuvToRgbParams* out) {
  LumaCoeffs k;
  if (!CoeffsForMatrix(f.matrix, &k)) {
    return false;
  }
  const double kg = k.kg();
  out->m = {1.0, 0.0, 2.0 * (1.0 - k.kr),
            1.0, -2.0 * (1.0 - k.kb) * k.kb / kg, -2.0 * (1.0 - k.kr) * k.kr / kg,
            1.0, 2.0 * (1.0 - k.kb), 0.0};
  const double cs = CodeScale(f.layout, f.bitDepth);
  const CodeLevels l = LevelsFor(f.range, f.bitDepth);
  out->scale = {cs / l.yRange, cs / l.cRange, cs / l.cRange};
  out->bias = {-l.black / l.yRange, -l.mid / l.cRange, -l.mid / l.cRange};
  out->chromaOffset = ChromaOffsetTexels(f.siting);
  return true;
}

Vec3 EvaluateYuvToRgb(const YuvToRgbParams& p, const Vec3& s) {
  const Vec3 yuv = {s[0] * p.scale[0] + p.bias[0], s[1] * p.scale[1] + p.bias[1],
                    s[2] * p.scale[2] + p.bias[2]};
  const Vec3 rgb = Multiply(p.m, yuv);
  return {Clamp01(rgb[0]), Clamp01(rgb[1]), Clamp01(rgb[2])};
}

bool MakeRgbToYuv(const YuvPlaneFormat& f, RgbToYuvParams* out) {
  LumaCoeffs k;
  if (!CoeffsForMatrix(f.matrix, &k)) {
    return false;
  }
  const double kg = k.kg();
  const double cb = 1.0 / (2.0 * (1.0 - k.kb));
  const double cr = 1.0 / (2.0 * (1.0 - k.kr));
  out->m = {k.kr,       kg,         k.kb,
            -k.kr * cb, -kg * cb,   (1.0 - k.kb) * cb,
            (1.0 - k.kr) * cr, -kg * cr, -k.kb * cr};
  const double cs = CodeScale(f.layout, f.bitDepth);
  const CodeLevels l = LevelsFor(f.range, f.bitDepth);
  out->scale = {l.yRange / cs, l.cRange / cs, l.cRange / cs};
  out->bias = {l.black / cs, l.mid / cs, l.mid / cs};
  out->chromaOffset = ChromaOffsetTexels(f.siting);
  return true;
}

Vec3 EvaluateRgbToYuv(const RgbToYuvParams& p, const Vec3& rgb) {
  const Vec3 yuv = Multiply(p.m, rgb);
  return {yuv[0] * p.scale[0] + p.bias[0], yuv[1] * p.scale[1] + p.bias[1],
          yuv[2] * p.scale[2] + p.bias[2]};
}

// --- 3D LUT ------------------------------------------------------------------------

Vec3 SampleLutTetrahedral(const Lut3D& lut, const Vec3& rgb) {
  const int n = lut.size;
  if (n < 2 || lut.data == nullptr) {
    return rgb;
  }
  auto at = [&](int r, int g, int b) {
    const size_t i = ((static_cast<size_t>(b) * n + g) * n + r) * 3;
    return Vec3{lut.data[i], lut.data[i + 1], lut.data[i + 2]};
  };
  double p[3];
  int i0[3];
  double f[3];
  for (int c = 0; c < 3; ++c) {
    p[c] = Clamp01(rgb[c]) * (n - 1);
    i0[c] = std::min(static_cast<int>(p[c]), n - 2);
    f[c] = p[c] - i0[c];
  }
  const int r0 = i0[0], g0 = i0[1], b0 = i0[2];
  const double fr = f[0], fg = f[1], fb = f[2];
  const Vec3 c000 = at(r0, g0, b0);
  const Vec3 c111 = at(r0 + 1, g0 + 1, b0 + 1);
  Vec3 out{};
  // One of six tetrahedra, chosen by the order of the fractions.
  auto mix = [&](const Vec3& a, const Vec3& b, double wa, double wb,
                 double w000, double w111) {
    for (int c = 0; c < 3; ++c) {
      out[c] = w000 * c000[c] + wa * a[c] + wb * b[c] + w111 * c111[c];
    }
  };
  if (fr >= fg) {
    if (fg >= fb) {  // r >= g >= b: 000, 100, 110, 111
      mix(at(r0 + 1, g0, b0), at(r0 + 1, g0 + 1, b0), fr - fg, fg - fb, 1 - fr, fb);
    } else if (fr >= fb) {  // r >= b > g: 000, 100, 101, 111
      mix(at(r0 + 1, g0, b0), at(r0 + 1, g0, b0 + 1), fr - fb, fb - fg, 1 - fr, fg);
    } else {  // b > r >= g: 000, 001, 101, 111
      mix(at(r0, g0, b0 + 1), at(r0 + 1, g0, b0 + 1), fb - fr, fr - fg, 1 - fb, fg);
    }
  } else {
    if (fb > fg) {  // b > g > r: 000, 001, 011, 111
      mix(at(r0, g0, b0 + 1), at(r0, g0 + 1, b0 + 1), fb - fg, fg - fr, 1 - fb, fr);
    } else if (fb > fr) {  // g >= b > r: 000, 010, 011, 111
      mix(at(r0, g0 + 1, b0), at(r0, g0 + 1, b0 + 1), fg - fb, fb - fr, 1 - fg, fr);
    } else {  // g > r >= b: 000, 010, 110, 111
      mix(at(r0, g0 + 1, b0), at(r0 + 1, g0 + 1, b0), fg - fr, fr - fb, 1 - fg, fb);
    }
  }
  return out;
}

Vec3 SampleLut1D(const Lut1D& lut, const Vec3& rgb) {
  const int n = lut.size;
  if (n < 2 || lut.data == nullptr) {
    return rgb;
  }
  Vec3 out{};
  for (int c = 0; c < 3; ++c) {
    const double p = Clamp01(rgb[c]) * (n - 1);
    const int i0 = std::min(static_cast<int>(p), n - 2);
    const double f = p - i0;
    const double a = lut.data[static_cast<size_t>(i0) * 3 + c];
    const double b = lut.data[static_cast<size_t>(i0 + 1) * 3 + c];
    out[c] = a + (b - a) * f;
  }
  return out;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
