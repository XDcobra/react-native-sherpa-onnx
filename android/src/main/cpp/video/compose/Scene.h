#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "compose/ColorStage.h"
#include "compose/ExternalColour.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The compositor's description of one output frame: a canvas with a
 * background and an ordered list of draws. It is pure data, built by
 * `SceneBuilder` from the export plan and an output time, and rendered by a
 * `GpuDevice` backend (or by the CPU reference in the host tests).
 *
 * Coordinates: canvas pixels, origin at the top-left corner, y down; pixel
 * (x, y) covers [x, x + 1) x [y, y + 1) and its centre is (x + 0.5, y + 0.5).
 * Row 0 of every image and texture is its top row. A backend whose render
 * target or texture origin is bottom-left (GLES) flips once, in its vertex
 * stage and its readback; the model never does.
 */

struct RectD {
  double x = 0;
  double y = 0;
  double w = 0;
  double h = 0;
};

/** Straight (not premultiplied) RGBA. */
struct Rgba {
  double r = 0;
  double g = 0;
  double b = 0;
  double a = 1;
};

enum class DrawKind {
  /** A decoded frame of a video source. */
  Video,
  /** A still image (E3 overlays, E24 image layers and segments). */
  Image,
  /** A run of text rasterised by the text stage (E26). */
  Text,
};

/** How the colour channels of a source texture relate to its alpha. */
enum class AlphaMode {
  /** Alpha is 1 everywhere (decoded video). */
  Opaque,
  /** Colour already multiplied by alpha (uploaded images, text atlases). */
  Premultiplied,
};

/**
 * Which pixels a draw shows. The builder fills in what it knows from the plan;
 * the textures of a video frame exist only once the frame is decoded, so a
 * video source names its frame (`frameIndex`, `framePtsUs`) and the renderer
 * binds it (see `FrameBinding`). Images and text already have a texture.
 */
struct SourceRef {
  DrawKind kind = DrawKind::Video;
  /** Which source of the composition: 0 is the main track (E24 adds layers). */
  int sourceIndex = 0;
  /** Video: presentation index on the source's timeline, and its pts. */
  int64_t frameIndex = -1;
  int64_t framePtsUs = 0;
  /** Visible size of the source in its own pixels (coded orientation). */
  int width = 0;
  int height = 0;
  SourceColor color;
  AlphaMode alpha = AlphaMode::Opaque;
  /** Image / text: `GpuDevice` texture id. 0 for video (bound per frame). */
  uint32_t texture = 0;
};

/**
 * Where a draw lands. The draw is a box of `width` x `height` canvas pixels
 * centred on (`cx`, `cy`), rotated clockwise by `rotationDeg` around its
 * centre. `height` 0 means "follows the aspect of the source rect" (the E24
 * box rule `{cx, cy, w, rotation}`); an explicit height covers E3 overlays,
 * which stretch an image into a free rectangle, and exact canvas fills whose
 * even output size differs from the source aspect by a fraction of a pixel.
 * `mirror` flips the source horizontally in the box's own frame, before the
 * rotation.
 */
struct DestTransform {
  double cx = 0;
  double cy = 0;
  double width = 0;
  double height = 0;
  double rotationDeg = 0;
  bool mirror = false;
};

/** Box height of `t` for a source rect (`t.height`, or the rect's aspect). */
double ResolvedHeight(const DestTransform& t, const RectD& srcRect);

enum class MaskShape {
  /** The box itself, hard edges (pixel centres decide, as the rasteriser). */
  None,
  /** The box, anti-aliased edges. */
  Rect,
  /** Rounded rectangle with `cornerRadius`. */
  Rounded,
  /** Corner radius = half the shorter side: a circle in a square box. */
  Circle,
};

struct Mask {
  MaskShape shape = MaskShape::None;
  /** Canvas pixels; used by `Rounded`. */
  double cornerRadius = 0;
  /** Width of the anti-aliased edge in canvas pixels. */
  double feather = 1.0;
};

/**
 * A band of `width` canvas pixels inside the mask edge, painted over the
 * content. `color` is already encoded for the output (`EncodeGraphicsColor`).
 */
struct Border {
  double width = 0;
  Rgba color{0, 0, 0, 0};
};

/**
 * E26: which text a `Text` draw shows and which of its layers (`TextLayer`):
 * the renderer asks its `TextTextureProvider` for the bitmap.
 */
struct TextRef {
  uint64_t runId = 0;
  int layer = 0;
};

struct Draw {
  SourceRef source;
  /** Source crop in source pixels (coded orientation, top-left origin). */
  RectD srcRect;
  DestTransform dst;
  Mask mask;
  Border border;
  double opacity = 1.0;
  ColorStageDesc colour;
  /**
   * Drawing order: by `tier` (0 the segment's picture, 1 E24 layers, 2 E3
   * overlays, 3 E26 texts, so captions are above every layer), then by `z`
   * inside a tier (lower first; equal keeps the list order).
   */
  int tier = 0;
  int z = 0;
  /** Which layer / overlay of the input produced this draw (-1: main track). */
  int layer = -1;
  TextRef text;
};

enum class BackgroundKind {
  Color,
  /** E23: a blurred, scaled copy of a source fills the canvas. */
  Blur,
};

struct BlurBackground {
  /** Gaussian radius in canvas pixels (downsampled separable blur). */
  double radius = 0;
  /** The source to blur and where it lands (usually "fill the canvas"). */
  SourceRef source;
  RectD srcRect;
  DestTransform dst;
  ColorStageDesc colour;
};

struct Background {
  BackgroundKind kind = BackgroundKind::Color;
  /** Encoded for the output; black is 0 in every transfer. */
  Rgba color{0, 0, 0, 1};
  BlurBackground blur;
};

struct Canvas {
  int width = 0;
  int height = 0;
  Background background;
};

struct Scene {
  /** Output time of the frame this scene draws. */
  int64_t outPtsUs = 0;
  /** Index of that frame on the output timeline. */
  int64_t outFrame = -1;
  /** Piece of the plan it belongs to; `blank` when that piece is a blank. */
  int piece = -1;
  bool blank = false;
  Canvas canvas;
  OutputColor output;
  /** Back to front (sorted by `z`, stable). */
  std::vector<Draw> draws;
};

/**
 * A decoded frame bound to a video draw at render time (G3). `lease` keeps
 * the decoder's buffer alive (a `VideoFrameLease`, a `CVPixelBuffer`, a
 * SurfaceTexture latch); the renderer hands it to `InFlightFrames` with the
 * fence of the submission that samples it, and it is released when that fence
 * completes. `encoding` is the frame's own matrix and range, which can differ
 * from the track's after a decoder fallback.
 */
struct FrameBinding {
  uint32_t planes[3] = {0, 0, 0};
  int planeCount = 0;
  /**
   * The planes are R16Uint / Rg16Uint (`SelectPlaneFormats` on GLES without
   * norm16): read by `yuv_to_rgb_uint`.
   */
  bool integerPlanes = false;
  /** True: one external (OES) texture, sampled by the hand-written stage. */
  bool external = false;
  /** External only: the SurfaceTexture transform (column-major), identity elsewhere. */
  float externalTransform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  /**
   * External only: how the input stage reads the texture, from the colour
   * probe of the decoder that produced it (`ExternalPlan`): the driver's RGB
   * as is or undone (`externalUndo` / `externalUndoBias`), or raw Y'CbCr with
   * `GL_EXT_YUV_target` (`externalYuv`). `Upload` never reaches the renderer.
   */
  ExternalMode externalMode = ExternalMode::DriverAsIs;
  Mat3 externalUndo = Identity3();
  Vec3 externalUndoBias{};
  YuvToRgbParams externalYuv{};
  /**
   * Driver RGB plans with a probed chroma shift (`ExternalPlan::chromaShiftX/Y`,
   * luma px; 0 = none): the input stage takes Y' from the pixel and Cb / Cr
   * from the shifted position, both read back to codes with
   * `externalToCodes`, then converts them with `externalStream`.
   */
  double externalChromaShift[2] = {0, 0};
  AffineMap externalToCodes{Identity3(), {0, 0, 0}};
  AffineMap externalStream{Identity3(), {0, 0, 0}};
  YuvEncoding encoding;
  int bitDepth = 8;
  PlaneLayout layout = PlaneLayout::Unorm8;
  std::shared_ptr<void> lease;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
