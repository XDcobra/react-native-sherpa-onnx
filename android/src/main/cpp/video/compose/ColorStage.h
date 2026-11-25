#pragma once

#include <cstdint>

#include "VideoTypes.h"
#include "compose/ColorMath.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Log curves that H.273 has no code for (E25). A source carries one through
 * container metadata (Apple's log transfer function key) or an override.
 *  - `AppleLog`: the curve of Apple's white paper, BT.2020 primaries; decoded
 *    and rendered for display by the compositor.
 *  - `Other`: a camera log whose curve the SDK does not implement (Apple Log 2,
 *    whose gamut is unpublished; Samsung Log, whose white paper carries no
 *    licence). Its signal is shown as it is, like a player shows it, and a
 *    LUT with `inputSpace: 'source'` reads it untouched.
 */
enum class LogCurve { None, AppleLog, Other };

/**
 * The full colour description of a draw's source pixels, every field
 * resolved (no "unspecified"): what the input stage needs to read them
 * (matrix, range, bit depth, plane layout, chroma siting) and what the colour
 * stage needs to convert them (primaries, transfer, log curve, peak).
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
   * Peak display light of the content, cd/m2 (PQ: MaxCLL, else the mastering
   * display's peak; 0 = unknown, then 1000). HLG and Log ignore it.
   */
  double peakNits = 0;
  /**
   * Dolby Vision without a compatible base layer (profile 5: IPTPQc2): its
   * pixels are not Y'CbCr of any H.273 space, so no stage can show them.
   */
  bool noCompatibleBase = false;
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
  /** Nominal peak of an HLG output (OOTF), cd/m2; also the HLG decode peak. */
  double hlgPeakNits = kHlgNominalPeakNits;
  ColorDescription tag;
};

/**
 * Colour space a LUT reads (E25 `lut.inputSpace`). The LUT's output is SDR
 * Rec.709 (BT.709 primaries, BT.1886 display encoding) for `Rec709`,
 * `AppleLog` and `Source`, and the same linear space for `Linear`.
 *  - `Rec709`: the picture rendered to SDR Rec.709 first (HDR tone mapped,
 *    the gamut compressed); with keep-HDR output the LUT's result is lifted
 *    back by the inverse tone map.
 *  - `AppleLog`: the Apple Log signal (the source must be Apple Log).
 *  - `Linear`: linear light in BT.709 primaries, 1.0 = 203 cd/m2 (BT.2408
 *    reference white); the file's domain sets the range above 1.
 *  - `Source`: the source's signal as stored (any camera log, e.g. Samsung
 *    Log with the maker's LUT).
 */
enum class LutInputSpace { Rec709, AppleLog, Linear, Source };

/**
 * E25 `colourOverride`: what a source's own description says is replaced
 * (wrong or missing tags, a log clip tagged as Rec.709). Matrix and range stay
 * the decoder's (the input stage reads planes with them).
 */
struct ColourOverride {
  /** H.273 transfer code, 0 = keep the source's. */
  int transfer = 0;
  /** Set with `transfer`: the log curve (None for a plain transfer). */
  LogCurve log = LogCurve::None;
  /** H.273 primaries code, 0 = keep the source's. */
  int primaries = 0;
  bool any() const { return transfer != 0 || primaries != 0; }
};

/** The source's description with `o` applied. */
SourceColor ApplyColourOverride(const SourceColor& source, const ColourOverride& o);

/** Per-draw colour operations chosen by the app (E25). All default to "off". */
struct ColorOps {
  ColourOverride override;
  struct Lut {
    bool enabled = false;
    /** RGBA16F 3D texture (`GpuDevice`, `TextureType::Lut3D`); 0 with `size3d` 0. */
    uint32_t texture3d = 0;
    int size3d = 0;
    /** RGBA16F 2D texture holding the 1D entries, `kLut1dRowWidth` per row. */
    uint32_t texture1d = 0;
    int size1d = 0;
    double strength = 1.0;
    LutInputSpace inputSpace = LutInputSpace::Rec709;
    double domain3dMin[3] = {0, 0, 0};
    double domain3dMax[3] = {1, 1, 1};
    double domain1dMin[3] = {0, 0, 0};
    double domain1dMax[3] = {1, 1, 1};
    /** CPU copies for `EvaluateColorStage` (host tests); not owned. */
    const float* data3d = nullptr;
    const float* data1d = nullptr;
  } lut;

  bool any() const { return override.any() || lut.enabled; }
};

/** Entries per row of a 1D LUT texture (row-major, texelFetch(i % w, i / w)). */
inline constexpr int kLut1dRowWidth = 256;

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
  /** Apple Log, decode only: `AppleLogToDisplayNits`. */
  AppleLog = 6,
};

/** LUT modes shared with the shaders (`LUT_*` in colour.glsl). */
enum class LutMode : int { None = 0, Rec709 = 1, Linear = 2, Signal = 3 };

/** How a gamut step runs (`GAMUT_*` in colour.glsl). */
enum class GamutMode : int {
  Identity = 0,
  /** The matrix, negative channels clipped. */
  Matrix = 1,
  /** The matrix, then `CompressToGamut` towards the target's luminance. */
  Compress = 2,
};

struct GamutStep {
  GamutMode mode = GamutMode::Identity;
  Mat3 m = Identity3();
  /** Target luma weights for `Compress`. */
  LumaCoeffs luma;
};

/**
 * The per-draw colour stage, run before blending:
 *  1. decode the source transfer to linear display light (cd/m2 / 10000);
 *  2. the colour operations: a LUT in its input space, tone mapping (BT.2390
 *     EETF on the largest channel, `ToneMapMaxRgb`) where the source's peak is
 *     above the output's;
 *  3. convert the gamut to the output primaries (into a smaller gamut: colours
 *     outside it move towards grey to its edge, `CompressToGamut`);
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
  /** HLG nominal peak for the OOTF of an HLG / Log decode and an HLG encode. */
  double hlgPeakNits = kHlgNominalPeakNits;
  /** Main path: tone map (source peak -> output peak) before the gamut step. */
  bool toneMap = false;
  EetfParams eetf;
  /** Main path: source primaries -> output (no LUT), or BT.709 -> output (LUT). */
  GamutStep gamut;
  Curve encode = Curve::Identity;
  double encodeWhiteNits = kBt2408ReferenceWhiteNits;

  /** LUT (E25). */
  LutMode lutMode = LutMode::None;
  /**
   * The SDR Rec.709 render a Rec.709-output LUT reads (`Rec709`) or blends
   * with (`strength`): tone map to 203 cd/m2, gamut to BT.709, encoded with
   * `sdrCurve`. `Linear` uses `toSdr709` as its BT.709 conversion (no
   * compression).
   */
  bool toneMap709 = false;
  EetfParams eetf709;
  GamutStep toSdr709;
  Curve sdrCurve = Curve::Bt1886;
  /**
   * With keep-HDR output: the LUT's SDR result back through
   * `InverseToneMapMaxRgb` (to the source peak); `toneMap` then maps it to the
   * output peak where that is lower.
   */
  bool liftBack = false;
  ColorOps ops;

  /** Compatibility with the G1 fields: true when the main gamut step is the identity. */
  bool gamutIdentity() const { return gamut.mode == GamutMode::Identity; }
};

/** Transfer families as the stage sees them. */
enum class TransferFamily { Sdr, Linear, Pq, Hlg, Unsupported };
TransferFamily FamilyOfTransfer(int h273Transfer);

/** True for PQ and HLG transfers and Apple Log (scene light above diffuse white). */
bool IsHdrSource(const SourceColor& source);

/** Peak display light the stage assumes for a source on `output` (cd/m2). */
double SourcePeakNits(const SourceColor& source, const OutputColor& output);

/**
 * Builds the stage for one source on one output. Fails with
 * `VIDEO_INVALID_ARGUMENT` for transfers outside SDR / PQ / HLG / linear / Log,
 * primaries without known chromaticities, an `AppleLog` LUT on a source that
 * is not Apple Log, and an output that is not SDR, PQ or HLG. Never falls back
 * to a silent identity.
 */
Status BuildColorStage(const SourceColor& source, const OutputColor& output,
                       const ColorOps& ops, ColorStageDesc* out);

/**
 * CPU reference of the stage: encoded source RGB (0..1, not premultiplied) ->
 * encoded output RGB. Clamps to 0..1 after encoding, as an RGBA8 / RGB10_A2
 * target would (an RGBA16F canvas clamps in `to_output`). A LUT needs
 * `ops.lut.data3d` / `data1d`.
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
 * of the matrix's class, the matrix the pipeline infers from the size), and
 * E25's detection (Apple Log, the PQ peak from MaxCLL / the mastering display,
 * Dolby Vision's base layer).
 */
SourceColor SourceColorForTrack(const VideoTrackInfo& track, ColorRange pixelRange);

/**
 * The output colour of an export at parity with the CPU path: the pixels keep
 * the source's matrix, transfer and primaries (8-bit), in the range the
 * decoder delivered (`ExportColorDescription`), so every video draw's stage
 * is the identity. E25 uses it for SDR sources only (`OutputColorForRequest`).
 */
OutputColor OutputColorForExport(const VideoTrackInfo& track, ColorRange pixelRange,
                                 bool decoderKeepsHdrTransfer);

/** E25 `exportVideo({ dynamicRange, hdrFormat })`. */
enum class DynamicRange { Sdr, KeepHdr };
enum class HdrFormat { Auto, Hlg, Pq };

struct OutputRequest {
  DynamicRange range = DynamicRange::Sdr;
  HdrFormat format = HdrFormat::Auto;
};

/**
 * The output colour of a composition whose main clip is `track` (E25):
 *  - SDR (the default): an SDR main clip keeps today's parity output
 *    (`OutputColorForExport`); an HDR / Log main clip is tone mapped to 8-bit
 *    BT.709 (primaries, transfer, matrix; limited range).
 *  - keep-HDR: 10-bit BT.2020 (matrix BT.2020 non-constant luminance, limited
 *    range) with HLG or PQ: `hdrFormat`, else the main clip's own (HLG for
 *    HLG, Dolby Vision 8.4 and Apple Log; PQ for PQ). An SDR main clip without
 *    `hdrFormat` has no HDR to keep: SDR output, `*keptHdr` false.
 * Every field of the tag is written.
 */
OutputColor OutputColorForRequest(const VideoTrackInfo& track, ColorRange pixelRange,
                                  const OutputRequest& request, bool* keptHdr = nullptr);

/**
 * The static HDR metadata a keep-HDR output carries (MDCV / CLLI in the
 * bitstream and the container). PQ output: the main clip's mastering display
 * and content light level when it is PQ and has them; otherwise a mastering
 * display of BT.2020 primaries, D65, peak = the clip's peak as the stage maps
 * it (`SourcePeakNits`, at most 10000), black 0.0001 cd/m2, and no content
 * light level (unknown). HLG output and SDR output: none.
 */
HdrStaticInfo OutputHdrMetadata(const VideoTrackInfo& main, const OutputColor& output);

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
