#pragma once

#include <array>
#include <cstdint>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Reference colour math of the compositor, in double precision.
 *
 * These are the formulas the shaders implement (`compose/shaders/colour.glsl`
 * and `yuv_to_rgb` / `to_output`). The host tests check them against the
 * published values of the ITU documents, and the GPU golden tests compare the
 * shaders against them. Names follow the documents: an OETF maps scene light
 * to a signal, an EOTF maps a signal to display light. BT.709's OETF, BT.1886's
 * EOTF and the sRGB EOTF are three different curves.
 */

using Vec3 = std::array<double, 3>;
/** Row-major 3x3 matrix: `out[r] = sum_c m[r * 3 + c] * in[c]`. */
using Mat3 = std::array<double, 9>;

Mat3 Identity3();
Mat3 Multiply(const Mat3& a, const Mat3& b);
Vec3 Multiply(const Mat3& m, const Vec3& v);
/** Inverse of an invertible matrix (all matrices used here are). */
Mat3 Inverse(const Mat3& m);
bool IsIdentity(const Mat3& m, double tolerance = 1e-12);

/** ITU-T H.273 code points (the same numbers as FFmpeg's AVCOL_*). */
namespace h273 {
inline constexpr int kPrimariesBt709 = 1;
inline constexpr int kUnspecified = 2;
inline constexpr int kPrimariesBt470M = 4;
inline constexpr int kPrimariesBt601_625 = 5;
inline constexpr int kPrimariesBt601_525 = 6;
inline constexpr int kPrimariesSmpte240 = 7;
inline constexpr int kPrimariesBt2020 = 9;
inline constexpr int kPrimariesP3Dci = 11;
inline constexpr int kPrimariesP3D65 = 12;

inline constexpr int kTransferBt709 = 1;
inline constexpr int kTransferGamma22 = 4;
inline constexpr int kTransferGamma28 = 5;
inline constexpr int kTransferBt601 = 6;
inline constexpr int kTransferSmpte240 = 7;
inline constexpr int kTransferLinear = 8;
inline constexpr int kTransferSrgb = 13;
inline constexpr int kTransferBt2020_10 = 14;
inline constexpr int kTransferBt2020_12 = 15;
inline constexpr int kTransferPq = 16;
inline constexpr int kTransferHlg = 18;

inline constexpr int kMatrixRgb = 0;
inline constexpr int kMatrixBt709 = 1;
inline constexpr int kMatrixBt470bg = 5;
inline constexpr int kMatrixBt601 = 6;
inline constexpr int kMatrixSmpte240 = 7;
inline constexpr int kMatrixBt2020Ncl = 9;
inline constexpr int kMatrixBt2020Cl = 10;

inline constexpr int kRangeLimited = 1;
inline constexpr int kRangeFull = 2;
}  // namespace h273

// --- Transfer functions -----------------------------------------------------

/** BT.709 OETF: scene light 0..1 -> signal 0..1 (also BT.601, BT.2020 10-bit). */
double Bt709Oetf(double light);
double Bt709InverseOetf(double signal);

/** BT.1886 EOTF with Lw = 1, Lb = 0: signal^2.4 (relative display light). */
double Bt1886Eotf(double signal);
double Bt1886InverseEotf(double light);

/** IEC 61966-2-1 sRGB EOTF (piecewise, linear toe). */
double SrgbEotf(double signal);
double SrgbInverseEotf(double light);

/** SMPTE ST 2084 / BT.2100 PQ: signal 0..1 <-> display light in cd/m2 (0..10000). */
double PqEotf(double signal);
double PqInverseEotf(double nits);

/** BT.2100 HLG OETF: normalised scene light 0..1 <-> signal 0..1. */
double HlgOetf(double sceneLight);
double HlgInverseOetf(double signal);

/** BT.2100 HLG system gamma for a display of `peakNits`: 1.2 at 1000 cd/m2. */
double HlgSystemGamma(double peakNits);

/**
 * BT.2100 HLG OOTF (Lb = 0): normalised scene RGB 0..1 -> display RGB in
 * cd/m2, `Fd = Lw * Ys^(gamma - 1) * E`, Ys with the BT.2020 luma weights.
 */
Vec3 HlgOotf(const Vec3& sceneRgb, double peakNits);
Vec3 HlgInverseOotf(const Vec3& displayNits, double peakNits);

/** HLG signal -> display light (inverse OETF, then OOTF). */
Vec3 HlgEotf(const Vec3& signal, double peakNits);
Vec3 HlgInverseEotf(const Vec3& displayNits, double peakNits);

/**
 * BT.2408 reference level: SDR graphics white (100 % SDR) and HDR reference
 * white sit at 203 cd/m2. That is PQ 0.58 and HLG 0.75 (1000 cd/m2 display).
 */
inline constexpr double kBt2408ReferenceWhiteNits = 203.0;
/** BT.2100 HLG nominal peak used when the content signals none. */
inline constexpr double kHlgNominalPeakNits = 1000.0;

/** Parameters of the BT.2390 EETF, all luminances in cd/m2. */
struct EetfParams {
  /** Source (mastering) black and white. */
  double sourceBlackNits = 0.0;
  double sourcePeakNits = 1000.0;
  /** Target display black and peak. */
  double targetBlackNits = 0.0;
  double targetPeakNits = 203.0;
};

/**
 * BT.2390 EETF (section 5.4.1): maps a PQ signal mastered for the source range
 * onto the target range. Below the knee (KS = 1.5 * maxLum - 0.5) the signal
 * passes unchanged; above it a Hermite spline rolls it off so the source peak
 * lands exactly on the target peak; a black lift adds the target black.
 * Input and output are PQ signals.
 */
double Bt2390Eetf(double pqSignal, const EetfParams& p);

/**
 * Inverse of `Bt2390Eetf` on its range (lifting an SDR-mapped picture back to
 * HDR, E25): the PQ signal `e` with `Bt2390Eetf(e) == out`. The EETF is
 * strictly increasing up to the source peak, so the inverse is unique; below
 * the knee it is the identity, above it the spline is inverted by bisection
 * (`kEetfInverseSteps`, the shader runs the same). An `out` at or above the
 * target peak maps to the source peak. Black lift is not inverted (the
 * compositor maps with black 0).
 */
inline constexpr int kEetfInverseSteps = 24;
double Bt2390EetfInverse(double pqOut, const EetfParams& p);

/**
 * E25 tone mapping of one linear RGB value (display light, cd/m2): the BT.2390
 * EETF applied in the PQ domain to the largest channel, the colour scaled by
 * the ratio. Hue and saturation stay (per-channel curves shift both); a value
 * whose largest channel is below the knee passes unchanged.
 */
Vec3 ToneMapMaxRgb(const Vec3& nits, const EetfParams& p);
/** Inverse of `ToneMapMaxRgb` (`Bt2390EetfInverse` on the largest channel). */
Vec3 InverseToneMapMaxRgb(const Vec3& nits, const EetfParams& p);

// --- Log ----------------------------------------------------------------------

/**
 * Apple Log (Apple Log Profile white paper): scene-linear reflectance `R`
 * (0.18 = mid grey, 1 = diffuse white) <-> signal 0..1, BT.2020 primaries.
 * Three pieces: 0 below R0, `c (R - R0)^2` up to Rt, `gamma log2(R + beta) +
 * delta` above.
 */
double AppleLogEncode(double reflectance);
double AppleLogDecode(double signal);

/**
 * Scene light of HLG reference white (signal 0.75), `HlgInverseOetf(0.75)` =
 * 0.2647. E25 renders scene-referred Log footage for display by putting
 * diffuse white (reflectance 1) there and running the BT.2100 HLG OOTF: 18 %
 * grey lands at HLG 38 % (26 cd/m2), where BT.2408 places it, and highlights
 * above diffuse white keep their headroom (Apple Log codes up to reflectance 12).
 */
double HlgReferenceSceneWhite();

/** Display light (cd/m2, BT.2020 RGB) of an Apple Log signal, by that rendering. */
Vec3 AppleLogToDisplayNits(const Vec3& signal, double hlgPeakNits);

// --- Primaries ----------------------------------------------------------------

struct Chromaticities {
  double rx, ry, gx, gy, bx, by, wx, wy;
};

/** CIE 1931 xy of an H.273 primaries code; false for unknown codes. */
bool PrimariesChromaticities(int primaries, Chromaticities* out);

/** Linear RGB -> CIE XYZ (Y of white = 1) for the given primaries. */
Mat3 RgbToXyz(const Chromaticities& c);

/**
 * Linear RGB of `fromPrimaries` -> linear RGB of `toPrimaries`. Both must be
 * known codes with the same white point (all codes used here are D65 except
 * DCI-P3). Identity when they are equal.
 */
bool GamutMatrix(int fromPrimaries, int toPrimaries, Mat3* out);

/**
 * True when the compositor treats the two primaries as the same gamut: equal
 * codes, or both in the BT.709 class (BT.709, BT.601 625 / 525 and
 * unspecified). SDR video pipelines do not convert between the BT.601 and
 * BT.709 primaries, and today's export never did.
 */
bool SameGamutClass(int a, int b);

// --- YUV <-> RGB -----------------------------------------------------------------

struct LumaCoeffs {
  double kr = 0.2126;
  double kb = 0.0722;
  double kg() const { return 1.0 - kr - kb; }
};

/**
 * Gamut mapping after a conversion to a smaller gamut (E25, BT.2020 ->
 * BT.709). Colours inside the target gamut pass unchanged; a colour outside
 * it moves towards the grey of its own luminance (in the target's luma
 * weights) until it reaches the gamut edge, so its luminance and hue stay
 * (no channel clipping, which shifts hue). With the reach
 * `d = max_c (Y - c) / Y` (1 = a channel at 0, above 1 = outside), the colour
 * is scaled towards grey by 1 / d when d > 1. Non-positive luminance gives
 * black.
 *
 * A soft knee below the edge (compressing in-gamut colours near it, as ACES'
 * reference gamut compression does) was tried and dropped: in linear light it
 * lifts the zero channels of saturated BT.709 colours, which BT.1886 then
 * shows as 40-70 codes (a pure yellow got blue 71/255), and most HDR footage
 * is mastered inside BT.709 / P3.
 */
Vec3 CompressToGamut(const Vec3& linear, const LumaCoeffs& target);

/** Luminance weights of an H.273 primaries code (row Y of `RgbToXyz`). */
LumaCoeffs LumaOfPrimaries(int primaries);

/** Kr / Kb of an H.273 matrix code; false for RGB and unknown codes. */
bool CoeffsForMatrix(int matrix, LumaCoeffs* out);
int MatrixCode(ColorMatrix m);
LumaCoeffs CoeffsFor(ColorMatrix m);

/**
 * How a plane's code values sit in the texture the shader samples:
 * - `Unorm8`: 8-bit texture (R8 / RG8), sample = code / 255;
 * - `Msb16`: the code's bits are the high bits of a 16-bit unorm texture
 *   (iOS x420, Android P010): sample = code * 2^(16 - bits) / 65535;
 * - `Lsb16`: the low bits of a 16-bit texture (FFmpeg yuv420p10le uploads):
 *   sample = code / 65535.
 */
enum class PlaneLayout { Unorm8, Msb16, Lsb16 };

/** Multiplier from a normalised texture sample to a code value. */
double CodeScale(PlaneLayout layout, int bitDepth);

/** Code levels of a range at a bit depth (H.273 / BT.709 / BT.2100). */
struct CodeLevels {
  double black;   // luma code of black
  double yRange;  // luma code span black..white
  double mid;     // chroma code of zero
  double cRange;  // chroma code span for -0.5..0.5
};
CodeLevels LevelsFor(ColorRange range, int bitDepth);

/**
 * H.273 chroma sample location (`chroma_sample_loc_type`). H.264 / HEVC
 * 4:2:0 default to type 0 ("left": co-sited with the even luma columns,
 * between two rows, as MPEG-2).
 */
enum class ChromaSiting : int {
  Left = 0,
  Center = 1,
  TopLeft = 2,
  Top = 3,
  BottomLeft = 4,
  Bottom = 5,
};

/**
 * Where luma pixel centres fall in the chroma plane, in chroma texels:
 * chroma coordinate = luma coordinate / 2 + offset, for coordinates where
 * texel i spans [i, i + 1) and its centre is i + 0.5. Left: (0.25, 0); centre:
 * (0, 0); top: +0.25 vertically; bottom: -0.25.
 */
std::array<double, 2> ChromaOffsetTexels(ChromaSiting siting);

/**
 * `yuv_to_rgb` as uniforms: `yuv = sample * scale + bias` gives Y' 0..1 and
 * Cb / Cr -0.5..0.5, then `rgb = m * yuv`. The shader clamps RGB to 0..1.
 */
struct YuvToRgbParams {
  Mat3 m{};
  Vec3 scale{};
  Vec3 bias{};
  std::array<double, 2> chromaOffset{};
};

/** Planes of one YUV source: matrix, range and how the codes sit in textures. */
struct YuvPlaneFormat {
  int matrix = h273::kMatrixBt709;
  ColorRange range = ColorRange::Limited;
  int bitDepth = 8;
  PlaneLayout layout = PlaneLayout::Unorm8;
  ChromaSiting siting = ChromaSiting::Left;
};

bool MakeYuvToRgb(const YuvPlaneFormat& format, YuvToRgbParams* out);
/** `rgb = clamp(m * (sample * scale + bias), 0, 1)`; `sample` = (Y, Cb, Cr). */
Vec3 EvaluateYuvToRgb(const YuvToRgbParams& p, const Vec3& sample);

/**
 * `to_output` as uniforms: `yuv = m * rgb` (Y' 0..1, Cb / Cr -0.5..0.5), then
 * `sample = yuv * scale + bias` is what the target texture stores (code /
 * 255 for 8-bit; the 16-bit layouts as in `PlaneLayout`).
 */
struct RgbToYuvParams {
  Mat3 m{};
  Vec3 scale{};
  Vec3 bias{};
  std::array<double, 2> chromaOffset{};
};

bool MakeRgbToYuv(const YuvPlaneFormat& format, RgbToYuvParams* out);
/** Unrounded target sample for one RGB value (no clamp). */
Vec3 EvaluateRgbToYuv(const RgbToYuvParams& p, const Vec3& rgb);

// --- 3D LUT --------------------------------------------------------------------

/**
 * A cube LUT of `size`^3 RGB entries, red fastest (the `.cube` order):
 * entry (r, g, b) is at `((b * size + g) * size + r) * 3`.
 */
struct Lut3D {
  int size = 0;
  const float* data = nullptr;
};

/**
 * Tetrahedral interpolation of `rgb` (0..1, clamped) in the cube, as in the
 * `colour` shader. Reproduces any affine function of RGB exactly.
 */
Vec3 SampleLutTetrahedral(const Lut3D& lut, const Vec3& rgb);

/** A 1D LUT of `size` RGB entries (each channel its own curve), as in `.cube`. */
struct Lut1D {
  int size = 0;
  const float* data = nullptr;
};

/** Linear interpolation per channel of `rgb` (0..1, clamped), as the shader. */
Vec3 SampleLut1D(const Lut1D& lut, const Vec3& rgb);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
