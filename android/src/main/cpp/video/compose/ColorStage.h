#pragma once

#include <cstdint>

#include "VideoTypes.h"
#include "compose/ColorMath.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Log curves that H.273 has no code for (E25). A source carries one only
 * through an explicit override or container metadata.
 */
enum class LogCurve { None, AppleLog };

/**
 * The full colour description of a draw's source pixels, every field
 * resolved (no "unspecified"): what the input stage needs to read them
 * (matrix, range, bit depth, plane layout, chroma siting) and what the colour
 * stage needs to convert them (primaries, transfer, log curve).
 *
 * For a video source these are the track's values. The frame binding (see
 * `FrameBinding` in `Scene.h`) replaces matrix and range by the encoding of
 * the decoder that produced each frame, which can change midstream.
 */
struct SourceColor {
  int primaries = h273::kPrimariesBt709;
  int transfer = h273::kTransferBt709;
  int matrix = h273::kMatrixBt709;
  ColorRange range = ColorRange::Limited;
  int bitDepth = 8;
  PlaneLayout layout = PlaneLayout::Unorm8;
  ChromaSiting siting = ChromaSiting::Left;
  LogCurve log = LogCurve::None;
  /**
   * SDR graphics (images, text, solid colours) rather than camera video. On
   * HDR output they sit at BT.2408 graphics white (203 cd/m2).
   */
  bool graphics = false;
};

/**
 * What the canvas is encoded in, and what the output file says.
 *
 * `primaries` / `transfer` / `matrix` / `range` / `bitDepth` are resolved
 * values the shaders use. `tag` is what gets written to the stream and the
 * container; it may leave fields unspecified where the source did (the export
 * never invents a description, see `ExportColorDescription`).
 */
struct OutputColor {
  int primaries = h273::kPrimariesBt709;
  int transfer = h273::kTransferBt709;
  int matrix = h273::kMatrixBt709;
  ColorRange range = ColorRange::Limited;
  int bitDepth = 8;
  ChromaSiting siting = ChromaSiting::Left;
  /** Nominal peak of an HLG output (OOTF), cd/m2. */
  double hlgPeakNits = kHlgNominalPeakNits;
  ColorDescription tag;
};

/** Tone mapping of an HDR source onto a lower peak (E25). */
enum class ToneMap { None, Bt2390 };

/** Colour space a LUT expects its input in (E25 `lut.inputSpace`). */
enum class LutInputSpace { Rec709, AppleLog, Linear };

/**
 * The colour operations of a draw, applied in linear light between the
 * transfer decode and the gamut conversion (E25). All default to "off".
 */
struct ColorOps {
  ToneMap toneMap = ToneMap::None;
  /** Mastering peak of the source (MDCV / CLLI), 0 = 1000 cd/m2 by default. */
  double sourcePeakNits = 0;
  /** Target peak, 0 = BT.2408 reference white for SDR output. */
  double targetPeakNits = 0;
  /** Log footage decoded with this curve; overrides the source transfer. */
  LogCurve logDecode = LogCurve::None;
  struct Lut {
    bool enabled = false;
    /** Texture handle id of the RGBA16F 3D texture (`GpuDevice`). */
    uint32_t texture = 0;
    int size = 0;
    double strength = 1.0;
    LutInputSpace inputSpace = LutInputSpace::Rec709;
    double domainMin[3] = {0, 0, 0};
    double domainMax[3] = {1, 1, 1};
  } lut;

  bool any() const {
    return toneMap != ToneMap::None || logDecode != LogCurve::None || lut.enabled;
  }
};

/**
 * Curve identifiers shared with the shaders. `compose/shaders/colour.glsl`
 * declares the same numbers (`CURVE_*`); a host test keeps them equal.
 */
enum class Curve : int {
  /** No conversion: the stage passes the encoded value through. */
  Identity = 0,
  /** BT.1886 (gamma 2.4), display-referred SDR video. */
  Bt1886 = 1,
  Srgb = 2,
  Pq = 3,
  Hlg = 4,
  Linear = 5,
};

/**
 * The per-draw colour stage, run before blending:
 *  1. decode the source transfer to linear display light (cd/m2 / 10000);
 *  2. apply the colour operations;
 *  3. convert the gamut to the output primaries;
 *  4. encode with the output transfer.
 * `identity` short-cuts all four (SDR source on SDR output of the same gamut,
 * no operations): the shader then passes the encoded values through, which is
 * what the CPU export did.
 */
struct ColorStageDesc {
  bool identity = true;
  Curve decode = Curve::Identity;
  /** Display light of signal 1.0 for SDR curves, cd/m2 (BT.2408: 203). */
  double decodeWhiteNits = kBt2408ReferenceWhiteNits;
  ColorOps ops;
  Mat3 gamut = Identity3();
  bool gamutIdentity = true;
  Curve encode = Curve::Identity;
  double encodeWhiteNits = kBt2408ReferenceWhiteNits;
  /** HLG nominal peak for the OOTF of an HLG decode / encode. */
  double hlgPeakNits = kHlgNominalPeakNits;
};

/** Transfer families as the stage sees them. */
enum class TransferFamily { Sdr, Linear, Pq, Hlg, Unsupported };
TransferFamily FamilyOfTransfer(int h273Transfer);

/**
 * Builds the stage for one source on one output. Fails with
 * `VIDEO_INVALID_ARGUMENT` where the combination is not implemented yet
 * (tone mapping HDR to SDR, Log, LUTs: E25; transfers outside SDR / PQ / HLG /
 * linear; primaries without known chromaticities). Never falls back to a
 * silent identity.
 */
Status BuildColorStage(const SourceColor& source, const OutputColor& output,
                       const ColorOps& ops, ColorStageDesc* out);

/**
 * CPU reference of the stage: encoded source RGB (0..1, not premultiplied) ->
 * encoded output RGB. Clamps to 0..1 after encoding, as an RGBA8 / RGB10_A2
 * target would (an RGBA16F canvas clamps in `to_output`).
 */
Vec3 EvaluateColorStage(const ColorStageDesc& stage, const Vec3& rgb);

/**
 * A solid graphics colour (background, border; sRGB, straight alpha) encoded
 * for the output, as the draws' colour stages would encode an SDR graphic.
 */
Status EncodeGraphicsColor(const Vec3& srgb, const OutputColor& output, Vec3* out);

/**
 * Resolved description of a decoded video track: what the stream says, with
 * the pipeline's assumptions where it says nothing (BT.709 transfer, primaries
 * of the matrix's class, the matrix the pipeline infers from the size).
 */
SourceColor SourceColorForTrack(const VideoTrackInfo& track, ColorRange pixelRange);

/**
 * The output colour of an export at parity with the CPU path: the pixels keep
 * the source's matrix, transfer and primaries (8-bit), in the range the
 * decoder delivered (`ExportColorDescription`), so every video draw's stage
 * is the identity.
 */
OutputColor OutputColorForExport(const VideoTrackInfo& track, ColorRange pixelRange,
                                 bool decoderKeepsHdrTransfer);

/**
 * Fills every unspecified field of `out->tag` with what the pixels are
 * converted to (G5: every export writes its full description, VUI and
 * container, also for untagged sources): the matrix the pipeline reads the
 * source with (inferred from the size when untagged), the primaries and
 * transfer that pair with it as MediaCodec's `color-standard` pairs them
 * (BT.601 = SMPTE 170M primaries and curve, BT.709, BT.2020), and the output
 * range. Fields the source tagged keep their values.
 */
void CompleteOutputTag(OutputColor* out);

/** Image overlays (stb / platform decoders): sRGB, full-range RGB, graphics. */
SourceColor ImageSourceColor();

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
