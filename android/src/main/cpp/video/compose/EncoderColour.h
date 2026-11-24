#pragma once

#include <string>
#include <vector>

#include "compose/ColorStage.h"
#include "compose/ExternalColour.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Colour of a Surface-input encoder (G4). With `EncoderInput::Surface` the
 * compositor writes RGB and the codec converts it to Y'CbCr with a matrix and
 * range it picks; the colour keys (`color-standard/-transfer/-range`) set what
 * the bitstream says, not necessarily what the converter does (G0: the
 * emulator's and the MediaTek phone's encoders converted with BT.709 whatever
 * was asked). A probe per encoder name (and declared output) measures it: a
 * frame of flat patches with known RGB is encoded, the stream decoded to codes
 * on the CPU, and `codes = m * rgb + bias` fitted (`FitEncoder`). When that is
 * not the declared output's conversion D, `to_output` writes
 * `rgb' = C^-1(D(rgb))` instead of `rgb`, so the codec's C lands on D's codes
 * (`PlanEncoderCompensation`). RGB is 0..1, codes are code values of the
 * output depth (0..255 / 0..1023).
 */

/** A probe patch: its RGB, and whether it is mid-gamut (fit) or a check. */
struct EncoderPatch {
  Vec3 rgb{};
  bool fit = true;
};

/**
 * The probe frame: `cols` x `rows` flat patches of `patch` px on a
 * `width` x `height` frame (sizes every encoder takes: MediaTek >= 160x128,
 * the emulator's HEVC <= 512x512). A patch is read as the mean of its centre,
 * `margin` px in from every edge (chroma bleed and rate control at the edges).
 */
struct EncoderProbeLayout {
  int width = 256;
  int height = 256;
  int cols = 4;
  int rows = 4;
  int patch = 64;
  int margin = 16;
};

/** 16 patches: 10 mid-gamut (fit) and 6 checks (75 % bars, grey ramp ends). */
std::vector<EncoderPatch> EncoderProbePatches();

/** The conversion a standard (matrix, range, depth) does: RGB -> codes. */
bool StandardEncode(int matrix, ColorRange range, int bitDepth, AffineMap* out);

/** Least-squares `codes = m * rgb + bias` over the fit patches; `rmsCodes` residual. */
bool FitEncoder(const std::vector<EncoderPatch>& patches, const std::vector<Vec3>& codes,
                AffineMap* out, double* rmsCodes);

/** The standard closest to a measured conversion. */
struct EncoderMatch {
  int matrix = 0;
  ColorRange range = ColorRange::Limited;
  /** Largest code difference to that standard over mid-gamut RGB. */
  double errorCodes = 1e9;
};
EncoderMatch ClassifyEncoder(const AffineMap& measured, int bitDepth);

struct EncoderTolerance {
  /** Within this of the declared conversion the codec already does it (no compensation). */
  double matchCodes = 1.5;
  /** Largest fit residual (above: not an affine converter; refuse the probe). */
  double fitRmsCodes = 1.5;
  /** Largest error on the check patches after compensation. */
  double checkCodes = 2.0;
  /**
   * Largest distance of the measured check patches from the fit: above, the
   * converter clamps or bends saturated colours (a software encoder's rate
   * control at the probe size leaves about 2.5 codes; a clamp is 20+).
   */
  double linearityCodes = 4.0;
  /** A fit within this of a standard conversion is that standard. */
  double classifyCodes = 3.0;
};

struct EncoderCompensation {
  /**
   * False: the probe cannot be trusted (not affine, or the measured check
   * patches are off the fit: the converter clamps or bends).
   */
  bool ok = false;
  /**
   * The compensated output reaches the declared codes on the check patches
   * too. False when the compensation needs RGB outside 0..1 there (a BT.709
   * converter cannot make BT.601 codes of saturated colours from an 8-bit
   * surface): then the output should declare the codec's own conversion
   * (`codec`) instead of compensating.
   */
  bool exact = false;
  /** The fit is affine (the probe measured a matrix at all). */
  bool affine = false;
  /** The measured conversion is a standard one (`codec`, within `classifyCodes`). */
  bool standard = false;
  /** The codec already converts as declared: `to_output` writes RGB as is. */
  bool identity = true;
  /** `rgb' = map(rgb)`, the `to_output` RGBA uniforms (m0..m2, bias). */
  AffineMap map;
  EncoderMatch codec;
  double fitRmsCodes = 0;
  /** Largest code error on the check patches against the declared codes, clamping included. */
  double checkErrorCodes = 0;
  /**
   * How far the compensated RGB of the checks leaves 0..1 (it is clamped by
   * the 8-bit surface): the part of the gamut the compensation cannot reach.
   */
  double maxOutOfRange = 0;
  std::string why;
};

/**
 * Plans `to_output` for a measured codec conversion and the declared output
 * (`declared.matrix`, `.range`, `.bitDepth`).
 */
EncoderCompensation PlanEncoderCompensation(const std::vector<EncoderPatch>& patches,
                                            const std::vector<Vec3>& codes,
                                            const OutputColor& declared,
                                            const EncoderTolerance& tol = {});

/**
 * What a Surface output writes and says, from the probe and the declared
 * output (G4; the export applies it in G5, before the encoder is configured,
 * so the colour keys and the VUI say what the pixels are):
 *  - the codec converts with a standard matrix and range: declare those
 *    (`retagged` when they differ from `declared`), write RGB as is. BT.601,
 *    BT.709 and unspecified primaries are one gamut class, so the colour stage
 *    stays the identity; the primaries and transfer follow the matrix
 *    (MediaCodec's `color-standard` pairs them), e.g. BT.601 = SMPTE 170M.
 *    Measured on devices: MediaTek and Unisoc encoders convert with one
 *    matrix whatever the keys say (BT.709 / BT.601);
 *  - a non-standard but affine converter that a compensation reaches
 *    exactly: compensate in `to_output`;
 *  - a probe that failed or measured no matrix: as declared, uncompensated
 *    (`trusted` false; the caller decides whether that is acceptable).
 */
struct SurfaceOutputPlan {
  OutputColor output;
  AffineMap compensation;
  bool retagged = false;
  bool trusted = false;
  std::string why;
};
SurfaceOutputPlan PlanSurfaceOutput(const EncoderCompensation& probe, const OutputColor& declared);

/** The codes the codec gives for `rgb` written through `comp` (clamped to 0..1 first). */
Vec3 PredictEncodedCodes(const AffineMap& codec, const AffineMap& comp, const Vec3& rgb);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
