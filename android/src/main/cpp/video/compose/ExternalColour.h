#pragma once

#include <string>
#include <vector>

#include "compose/ColorMath.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Colour on the SurfaceTexture path (G3). A decoder that renders into a
 * SurfaceTexture hands the GPU an external image; what sampling it returns is
 * the driver's choice:
 *  - `samplerExternalOES`: RGB, converted with a matrix and range the driver
 *    picks (G0: the emulator used BT.601 for BT.709 and BT.2020 streams; the
 *    MediaTek phone followed the stream's tags and did not clamp);
 *  - `__samplerExternal2DY2YEXT` (`GL_EXT_YUV_target`): the raw Y'CbCr samples,
 *    normalised in a way the driver also picks (8-bit: code / 255).
 * A probe per decoder name (on first use, cached for the process) decodes a
 * bundled clip with known patches through the same decoder and measures both
 * (`ProbePatch`, `probe/ProbeClips.h`). This file is
 * the maths: fit the measured response, classify it, and plan how the input
 * stage reads such frames. Codes are the stream's code values (0..255 for
 * 8-bit, 0..1023 for 10-bit).
 */

/** `out = m * code + bias`: one sampler response, codes (Y, Cb, Cr) -> values. */
struct AffineMap {
  Mat3 m{};
  Vec3 bias{};
};

Vec3 Apply(const AffineMap& a, const Vec3& code);
AffineMap Inverse(const AffineMap& a);
/** `outer(inner(x))`. */
AffineMap Compose(const AffineMap& outer, const AffineMap& inner);

/** The RGB a standard conversion gives for codes of `matrix` / `range` (no clamp). */
bool StandardDecode(int matrix, ColorRange range, int bitDepth, AffineMap* out);

/** One measurement: the codes of a patch and the value the sampler returned. */
struct ProbeSample {
  Vec3 code{};
  Vec3 value{};
  /** Mid-gamut under every candidate (used for the fit) or a check patch. */
  bool fit = true;
};

/**
 * Least-squares affine fit of `value = m * code + bias` over the `fit`
 * samples (needs four that span the code space). `rms` is the residual over
 * them, in value units.
 */
bool FitAffine(const std::vector<ProbeSample>& samples, AffineMap* out, double* rms);

/** The standard (matrix, range) closest to a measured RGB response. */
struct DriverMatch {
  int matrix = 0;
  ColorRange range = ColorRange::Limited;
  /** Largest RGB difference to that standard over the mid-gamut codes, 0..1. */
  double error = 1.0;
};
DriverMatch ClassifyDriver(const AffineMap& driverRgb, int bitDepth);

/** How the input stage reads one stream's SurfaceTexture frames. */
enum class ExternalMode {
  /** The driver's RGB is already the stream's: sample as is. */
  DriverAsIs,
  /** The driver used another matrix / range: the shader undoes it. */
  DriverUndo,
  /** `GL_EXT_YUV_target`: raw Y'CbCr, our own matrix. */
  YuvTarget,
  /** Neither fits (clipped, non-affine, too coarse): CPU frames and upload. */
  Upload,
};
const char* ExternalModeName(ExternalMode mode);

struct ExternalPlan {
  ExternalMode mode = ExternalMode::Upload;
  /** DriverAsIs / DriverUndo: driver RGB -> the stream's RGB. */
  Mat3 undo = Identity3();
  Vec3 undoBias{};
  /** YuvTarget: sample -> RGB (the `yuv_to_rgb` uniforms). */
  YuvToRgbParams yuv{};
  /** YuvTarget: the measured `sample = sampleScale * code + sampleOffset`, per channel. */
  Vec3 sampleScale{};
  Vec3 sampleOffset{};
  /** What the probe saw (logs, reports). */
  DriverMatch driver;
  double fitRms = 0;
  /** Largest error on the check patches after the plan, 0..1. */
  double checkError = 0;
  std::string why;
  /**
   * YuvTarget: the measured chroma shift (luma px; see `FitChromaPhase`),
   * carried to the input stage as `yuv.chromaOffset` (chroma texels, half of
   * it). 0 when the probe could not measure it.
   */
  double chromaShiftX = 0;
  double chromaShiftY = 0;
  std::string chromaWhy;
  /**
   * DriverAsIs / DriverUndo: the split of `undo` (= stream * toCodes), so a
   * chroma shift can combine Y' and Cb / Cr of two samples in code space:
   * driver RGB -> codes, codes -> the stream's RGB.
   */
  AffineMap driverToCodes{Identity3(), {0, 0, 0}};
  AffineMap streamDecode{Identity3(), {0, 0, 0}};
};

/** Tolerances of the probe decision (value units, 0..1). */
struct ProbeTolerance {
  /** A measured response within this of a standard is that standard. */
  double match = 1.5 / 255.0;
  /** Largest residual of the affine fit (above: not affine, e.g. tone mapped). */
  double fitRms = 1.0 / 255.0;
  /** Largest error of the reconstructed stream RGB on the check patches. */
  double check = 2.0 / 255.0;
  /**
   * 10-bit streams: fit residual that proves 10-bit precision (else upload).
   * Rounding the probe's 10-bit codes to 8 bits leaves about 0.3 / 255.
   */
  double fitRmsTenBit = 0.12 / 255.0;
};

/**
 * Plans the driver-converted path from a `samplerExternalOES` measurement of a
 * clip tagged like the stream (`streamMatrix` / `streamRange`: how the SDK
 * reads the stream).
 *  1. Fit the response; a poor fit (non-affine) means Upload.
 *  2. A response that matches the stream's own conversion is used as is.
 *  3. Otherwise the shader undoes it: RGB -> codes with the measured map, ->
 *     RGB with the stream's. The check patches (the stream's own saturated
 *     bars) must come back within tolerance: a driver that clipped them
 *     cannot be undone, and the plan is Upload.
 */
ExternalPlan PlanDriverRgb(const std::vector<ProbeSample>& samples, int streamMatrix,
                           ColorRange streamRange, int bitDepth,
                           const ProbeTolerance& tol = {});

/**
 * Plans the `GL_EXT_YUV_target` path from a raw-sample measurement: each
 * channel must be an affine function of its own code (`sample = a * code +
 * b`), with the precision the bit depth needs; the plan's uniforms then map
 * samples to the stream's RGB.
 */
ExternalPlan PlanYuvTarget(const std::vector<ProbeSample>& samples, int streamMatrix,
                           ColorRange streamRange, int bitDepth,
                           const ProbeTolerance& tol = {});

/**
 * Chroma siting of the driver's YUV reconstruction (`GL_EXT_YUV_target`).
 *
 * The raw samples of an external image come with the chroma plane already
 * reconstructed to the luma grid by the driver, at a siting the driver picks.
 * H.264 / HEVC streams (chroma location 0, MPEG-2) site chroma left
 * horizontally (on luma column 2j) and centred vertically; the plane path
 * models that (`YuvToRgbParams::chromaOffset` (+0.25, 0) chroma texels). A
 * driver that reconstructs centre-sited (measured: Mali-G57 on the Galaxy A03)
 * puts every chroma edge half a pixel off, which shows on saturated edges
 * (G4: 160x120 colour bars 4.1-4.6 codes off the reference round trip).
 *
 * The probe measures it from its own clip: across each patch edge where the
 * chroma steps, the sampled Cb / Cr profile is compared with a bilinear
 * reconstruction whose chroma samples sit at luma position `2j + 0.5 + s`
 * (pixel x has its centre at x + 0.5; s = 0 left / top, 0.5 centre), and `s`
 * is fitted. The input stage then samples Cb / Cr at `+ (s - target)` luma px,
 * which turns the driver's reconstruction into the stream's.
 */
struct ChromaEdgeProfile {
  /** Channel values at consecutive luma pixels along one axis (one Cb or Cr profile). */
  std::vector<double> values;
  /** Luma index of `values[0]`. */
  int first = 0;
  /** The first luma index on the far side of the step (even: a chroma texel boundary). */
  int edge = 0;
  /** The channel's value on the near and the far side. */
  double nearValue = 0;
  double farValue = 0;
};

struct ChromaPhase {
  /** False: no usable edge, or not a bilinear reconstruction; the shift is then 0. */
  bool measured = false;
  /** The fitted driver siting `s`, luma px. */
  double siting = 0;
  /** Luma px to add to the chroma sample position (`s - target`), 0 when not measured. */
  double shift = 0;
  /** Residual of the fit, relative to the step heights (0..1). */
  double rms = 0;
  int edges = 0;
  std::string why;
};

/**
 * Fits the driver siting over `profiles` (least squares on the values, so
 * larger steps weigh more) and returns the shift towards `targetSiting` (luma
 * px: 0 for the horizontal left siting of H.264 / HEVC, 0.5 for their
 * vertical centre siting). Steps below `minStep` (value units) are ignored; a
 * residual above `maxRms` (e.g. a nearest-neighbour reconstruction, which no
 * shift turns bilinear) gives no shift.
 */
ChromaPhase FitChromaPhase(const std::vector<ChromaEdgeProfile>& profiles, double targetSiting,
                           double minStep = 12.0 / 255.0, double maxRms = 0.1);

/** The profile a bilinear reconstruction sited at `siting` gives (tests, the fit's model). */
double BilinearEdgeModel(double pixelCentre, int edge, double siting);

/**
 * The SurfaceTexture transform without its filtering shrink.
 *
 * When a buffer is larger than its crop (a 1088-row buffer for 1080p), the
 * platform's `getTransformMatrix` maps the crop shrunk by half a texel (RGB
 * buffers) or one texel (YUV buffers) on each side, so bilinear filtering
 * never reads outside it (`GLConsumer::computeTransformMatrix`). For a
 * picture that must land pixel-exact, that is a 2-pixel stretch. For an
 * axis-aligned matrix of a crop at the buffer's origin (decoders crop that
 * way), this solves for the buffer size and the shrink and returns the exact
 * crop mapping. Rotated matrices, or ones that do not fit the model, are
 * returned unchanged (false). `visibleWidth` / `visibleHeight`: the crop size.
 */
bool RemoveCropShrink(const float in[16], int visibleWidth, int visibleHeight, float out[16]);

/** The transform the platform builds for a crop (tests; same model as above). */
void SurfaceTextureTransformForCrop(int bufferWidth, int bufferHeight, int cropWidth,
                                    int cropHeight, float shrink, float out[16]);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
