#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "VideoTypes.h"
#include "compose/Scene.h"
#include "core/Timeline.h"
#include "encode/ExportPlan.h"
#include "compose/text/TextRaster.h"
#include "compose/text/TextRuns.h"
#include "compose/text/TextSpec.h"
#include "encode/OverlayCompositor.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * SceneBuilder: pure functions from an export plan and an output time to the
 * `Scene` of that output frame. No GPU, no decoding: a video draw names the
 * frame it shows and the renderer binds it.
 *
 * Frame rule (the one rule for every path): the output timeline is the
 * export's frames, laid out exactly as `VideoExportSession` lays them out
 * (source pieces keep the frames whose midpoint lies in their range, blanks
 * are whole frames on the output fps grid). A time `t` shows the output frame
 * nearest to it: the first frame whose midpoint is at or after `t`
 * (`Timeline::FirstSampleAtOrAfterMid` applied to the output frames), so
 * export, preview seek, stills and thumbnails agree.
 *
 * Not switched yet: `IterateRequest` fps / strideUs sampling and
 * `DecodeSession::Acquire` still pick the frame covering a time
 * (`Timeline::SampleAtPts`). They move to this rule when those paths render
 * through the compositor (G5 stills, G6 preview and thumbnails).
 *
 * The plan-timing helpers below repeat the export's private ones
 * (`SnapPlanToFrames`, `BlankFrameCount`, `FrameGridUs`, `OutputSize`,
 * `FpsFrom` in `VideoExportSession.cpp`); a host test runs the real export
 * and checks frame for frame that both agree. G5 deletes the export's copies.
 */

/**
 * A source of the composition: a video (today: the clip of the export), or
 * with `image` set a still (E24 image segments and layers, declared).
 */
struct VideoSourceInfo {
  /** Presentation-ordered samples; required when the plan has a source piece. */
  const Timeline* timeline = nullptr;
  /** Size of the decoded picture (coded orientation). */
  int width = 0;
  int height = 0;
  /** Upright size (after the rotation); 0 = derived from width / height. */
  int displayWidth = 0;
  int displayHeight = 0;
  VideoTransform transform;
  Rational nominalFps;
  SourceColor color;
  /** E24: an uploaded image instead of a timeline (still segment / layer). */
  std::optional<SourceRef> image;
};

/** E23 per-piece framing. */
enum class Fit {
  /** Fill the canvas exactly (today: canvas and picture have one aspect). */
  Stretch,
  /** Cover the canvas, cropping what overflows. */
  Fill,
  /** Fit inside the canvas, background around it. */
  Contain,
};

/** E23 `segments[].crop`: centre (0..1 of the picture) and zoom (>= 1). */
struct CropSpec {
  double x = 0.5;
  double y = 0.5;
  double zoom = 1.0;
};

/**
 * Per-piece look (E23 framing, E25 colour). Defaults are today's export. The
 * piece's source (E24 `segments[].source`) is `ExportPiece::source`.
 */
struct PieceLook {
  Fit fit = Fit::Stretch;
  std::optional<CropSpec> crop;
  ColorOps colour;
};

/** An E3 overlay with its image already decoded and uploaded. */
struct OverlayInput {
  ExportOverlaySpec spec;
  /** `kind` Image, texture, size, `ImageSourceColor()`, premultiplied. */
  SourceRef image;
};

/** E24 `layers[].shape`. */
enum class LayerShape {
  /** The box; whole-pixel edges when it is not rotated (tiles meet without seams). */
  Rect,
  /** Rounded corners, `cornerRadius`. */
  Round,
  /** The largest circle in the box; the crop is narrowed to a square first. */
  Circle,
};

/**
 * E24 layer: a video or an image of `sources[sourceIndex - 1]` drawn over the
 * segments for `[fromUs, toUs)` of the output timeline. Lengths are fractions,
 * so a still, a thumbnail and the preview look like the export at any size.
 */
struct LayerInput {
  /** k >= 1: `CompositionInput::sources[k - 1]`. */
  int sourceIndex = 1;
  int64_t fromUs = 0;
  int64_t toUs = 0;
  /**
   * The source time shown at `fromUs` (on the source's own timeline). Output
   * time t shows the source frame nearest to `sourceInUs + (t - fromUs)` (the
   * first frame whose midpoint is at or after it, as the export's frame rule);
   * past the source's last frame that frame stays.
   */
  int64_t sourceInUs = 0;
  /** Box centre in fractions of the canvas, width in fractions of its width. */
  double cx = 0.5;
  double cy = 0.5;
  double w = 0.5;
  /** Clockwise, degrees, about the box centre. */
  double rotationDeg = 0;
  /** The part of the upright source shown, fractions of it; the box height follows its aspect. */
  std::optional<RectD> crop;
  LayerShape shape = LayerShape::Rect;
  /** `Round`: the corner radius as a fraction of the box's shorter side (0..0.5). */
  double cornerRadius = 0;
  /** A band inside the edge: width as a fraction of the canvas' shorter side, straight sRGB. */
  double borderWidth = 0;
  Rgba borderColor{1, 1, 1, 1};
  double opacity = 1.0;
  int z = 0;
  ColorOps colour;
};

/**
 * E23 canvas. `width` x `height` is the canvas in pixels before `maxSide`
 * (0 x 0: the upright clip). `maxSide` then scales it, as it scales the clip
 * (`CanvasOutputSize`). `blurRadius` is the Gaussian sigma in pixels of that
 * unscaled canvas; the scene's blur scales with the output size, so a small
 * still or thumbnail of the composition looks like the export.
 */
struct CanvasSpec {
  int width = 0;
  int height = 0;
  BackgroundKind background = BackgroundKind::Color;
  /** sRGB; encoded for the output by the builder. */
  Vec3 color{0, 0, 0};
  double blurRadius = 0;
};

struct CompositionInput {
  /** As `BuildExportPlan` made it; `Composition::Prepare` puts it on frames. */
  ExportPlan plan;
  VideoSourceInfo main;
  /**
   * E24: further sources (videos, or images with `image` set), named by
   * `ExportPiece::source` and `LayerInput::sourceIndex` k >= 1 as
   * `sources[k - 1]`. Each video gets its own decode session.
   */
  std::vector<VideoSourceInfo> sources;
  /** Output frame rate of blanks; 0 = derived like the export. */
  int fps = 0;
  int maxSide = 0;
  CanvasSpec canvas;
  /** Empty, or one entry per plan piece. */
  std::vector<PieceLook> looks;
  std::vector<OverlayInput> overlays;
  std::vector<LayerInput> layers;
  /**
   * E26 texts: laid out by `textRasterizer` on the composition's canvas at
   * `Prepare`; their bitmaps are made by a `text::TextAtlas` at render time.
   */
  std::vector<text::TextSpec> texts;
  /** Required when `texts` is not empty; not owned, used during `Prepare` only. */
  text::TextRasterizer* textRasterizer = nullptr;
  OutputColor output;
};

/** A decoded frame one output frame needs (E24: of any video source). */
struct SourceFrame {
  int source = 0;
  int64_t frame = -1;
  int64_t ptsUs = 0;
};

/** One frame of the output timeline. */
struct OutputFrame {
  int64_t index = -1;
  int64_t outPtsUs = 0;
  int piece = -1;
  /** No decoded frame of the piece (a blank or an E16 still). */
  bool blank = false;
  /** The piece's source (0 = the export's clip; a still's image source). */
  int source = 0;
  /** Source pieces: presentation index on the source timeline, and its pts. */
  int64_t sourceFrame = -1;
  int64_t sourcePtsUs = 0;
};

// --- Canvas size and framing (E23) -----------------------------------------------

/**
 * The upright size of a picture: the display size, else the coded size
 * rotated by `rotationDegrees`.
 */
void UprightSize(int displayWidth, int displayHeight, int codedWidth, int codedHeight,
                 int rotationDegrees, int* w, int* h);

/**
 * The output size of a composition: the canvas (`canvas.width` x
 * `canvas.height`, or the upright clip when both are 0) scaled so that its
 * longest side is `maxSide` (truncating, never up; 0 = as is), each side at
 * least 2 and even. This is the one size function: `Composition`, the export's
 * encoder setup, stills, thumbnails, the preview and `getExportOutputSize` all
 * call it.
 */
void CanvasOutputSize(const CanvasSpec& canvas, int displayWidth, int displayHeight,
                      int codedWidth, int codedHeight, int rotationDegrees, int maxSide,
                      int* w, int* h);

/**
 * Where a picture lands on a canvas (E23): `window` is the part of the upright
 * picture that is shown, in upright picture pixels; `dest` is where that window
 * is drawn, in canvas pixels (whole pixels).
 *
 *  - `Stretch`: the whole picture onto the whole canvas (window = picture,
 *    dest = canvas), as the export did before E23.
 *  - `Fill`: the window has the canvas aspect and is the largest one inside
 *    the picture (the picture covers the canvas, the overflow is cropped);
 *    dest = the canvas.
 *  - `Contain`: the window is the picture; dest is the picture's aspect fitted
 *    inside the canvas and centred, the background shows around it.
 *
 * `crop` zooms the window in by `zoom` (>= 1) and centres it on (`x`, `y`) of
 * the picture (fractions); the window never leaves the picture. Under
 * `Contain` the zoomed window is drawn into the same dest.
 */
struct Framing {
  RectD window;
  RectD dest;
  /** True when dest covers the whole canvas (no background shows). */
  bool coversCanvas = true;
};

Framing ComputeFraming(Fit fit, const std::optional<CropSpec>& crop, double pictureWidth,
                       double pictureHeight, int canvasWidth, int canvasHeight);

/**
 * A rectangle of the upright picture (`window`) as a rectangle of the coded
 * frame: undoes the horizontal mirror, then the clockwise rotation.
 */
RectD UprightToCoded(const RectD& window, double uprightWidth, double uprightHeight,
                     int rotationDegrees, bool mirrorHorizontal, double codedWidth,
                     double codedHeight);

/**
 * The canvas and the per-piece looks as JS sends them (the `framing` option of
 * `exportVideo`, `exportVideoFrame`, `renderVideoThumbnails`): a flat array
 * `[width, height, background (0 colour, 1 blur), r, g, b, blurRadius]`
 * followed by `[fit (0 unset, 1 fill, 2 fit), x, y, zoom, hasCrop]` for each
 * plan piece (blank pieces carry zeros). An empty array is no framing at all.
 */
struct FramingSpec {
  CanvasSpec canvas;
  /** Empty (no framing), or one per piece. */
  std::vector<PieceLook> looks;
};

/** The canvas' ranges (both sides or none, 1..16384, blur radius 0..256). */
Status ValidateCanvas(const CanvasSpec& canvas);

/**
 * Parses the wire array for a plan of `pieces` pieces; `out` is left empty
 * for an empty array. Fails with `VIDEO_INVALID_ARGUMENT` on a wrong length.
 * Ranges (canvas size, zoom, ...) are checked by `Composition::Prepare`.
 */
Status ParseFraming(const std::vector<double>& wire, size_t pieces, FramingSpec* out);

// --- Plan timing (the export's rules) -----------------------------------------

/** The export's output fps: nominal rate rounded, else counted, else 30. */
int ExportFps(const Timeline* timeline, Rational nominalFps);

/**
 * The export's output size: the upright size (display size, else the coded
 * size rotated), scaled so the longest side is `maxSide` (truncating), each
 * side at least 2 and even.
 */
void ExportOutputSize(int displayWidth, int displayHeight, int codedWidth,
                      int codedHeight, int rotationDegrees, int maxSide, int* w,
                      int* h);

/** Output time of frame `k` of a blank on the exact `fps` grid. */
int64_t FrameGridUs(int64_t frame, int fps);

/** Frames of a blank: those whose midpoint lies in [0, blankUs); at least 1. */
int64_t BlankFrameCount(int64_t blankUs, int fps);

/**
 * Kept frames of a source range by the midpoint rule: `[*first, *past)`. A
 * range that holds no midpoint keeps the frame covering `fromUs`.
 */
void PieceFrameRange(const Timeline& timeline, int64_t fromUs, int64_t toUs,
                     int64_t* first, int64_t* past);

/** Puts every piece on whole frames and lays the pieces out again from 0. */
void SnapPlanToFrames(const Timeline* timeline, int fps, ExportPlan* plan);

/**
 * E24: the same for a plan whose pieces name sources: piece `p` is snapped on
 * `timelines[p.source]` (null for an image source).
 */
void SnapPlanToFrames(const std::vector<const Timeline*>& timelines, int fps, ExportPlan* plan);

// --- Composition ----------------------------------------------------------------

/**
 * A composition with its plan on whole frames, ready to answer "which frame,
 * which scene" for any output time. Cheap to copy (per-piece tables only).
 */
class Composition {
 public:
  /**
   * Validates `input` and snaps its plan. Fails with `VIDEO_INVALID_ARGUMENT`
   * on a missing timeline, an empty plan, `looks` of the wrong length, an
   * invalid overlay, or a feature that is declared but not implemented yet
   * (further sources, stills, layers, colour operations), an invalid canvas
   * (one side only, over 16384, a negative blur radius) or crop, or texts
   * without a text rasteriser.
   */
  static Result<Composition> Prepare(CompositionInput input);

  const ExportPlan& plan() const { return input_.plan; }
  /** The laid-out texts (E26), shared with the `TextAtlas` that rasterises them. */
  const std::shared_ptr<const text::TextRunList>& textRuns() const { return textRuns_; }
  int fps() const { return fps_; }
  int width() const { return width_; }
  int height() const { return height_; }
  int64_t durationUs() const { return input_.plan.durationUs; }
  int64_t frameCount() const { return frameCount_; }

  /** Frame `index` of the output timeline (0 .. frameCount() - 1). */
  Status FrameAt(int64_t index, OutputFrame* out) const;
  /**
   * The output frame shown at time `tUs`: the first whose midpoint is at or
   * after `tUs`; before 0 the first frame, past the end the last one.
   */
  Status FrameNear(int64_t tUs, OutputFrame* out) const;

  /** The scene of one output frame. */
  Result<Scene> SceneFor(const OutputFrame& frame) const;
  /** `FrameNear(tUs)`, then `SceneFor`. */
  Result<Scene> SceneAt(int64_t tUs) const;

  /**
   * E24: the decoded frames output frame `frame` shows, one per video source
   * (the piece's and every visible video layer's), in source order.
   */
  void VideoFramesFor(const OutputFrame& frame, std::vector<SourceFrame>* out) const;

  /** 1 + `sources.size()`: source 0 is the export's clip. */
  int sourceCount() const { return 1 + static_cast<int>(input_.sources.size()); }
  /** True for a video source some output frame shows (an image, or an unused source: false). */
  bool UsesVideo(int source) const;
  /** Source `k` (0 = the clip). */
  const VideoSourceInfo& source(int k) const;
  /** Output frames `[first, past)` in which source `k` is shown (empty for an unused one). */
  void SourceSpan(int k, int64_t* first, int64_t* past) const;
  /**
   * The most video sources shown in one output frame, each counted from
   * `leadFrames` before its first frame (a decoder opened ahead of its use)
   * to its last: the decoders the composition runs at once.
   */
  int PeakVideoSources(int64_t leadFrames = 0) const;
  /** The output frames `[*first, *past)` whose time lies in `[fromUs, toUs)`. */
  void FrameSpanOf(int64_t fromUs, int64_t toUs, int64_t* first, int64_t* past) const;

 private:
  struct PieceFrames {
    int64_t firstOutFrame = 0;
    int64_t count = 0;
    /** Source pieces: first kept presentation index. */
    int64_t firstSource = 0;
  };

  Status FrameInPiece(size_t piece, int64_t k, OutputFrame* out) const;
  const Timeline* TimelineOf(int source) const;
  Draw MainDraw(const OutputFrame& frame) const;
  /** E24: the draw of layer `i` at output frame `frame` (false: not visible then). */
  bool LayerDraw(size_t i, const OutputFrame& frame, Draw* out) const;
  /** E24: the source frame layer `i` shows at output time `outPtsUs`. */
  SourceFrame LayerFrame(size_t i, int64_t outPtsUs) const;
  /** E23: the blurred copy of the picture behind a letterboxed one. */
  BlurBackground BlurFor(const OutputFrame& frame) const;

  /** E23, per plan piece: the picture's place on the canvas. */
  struct PieceGeometry {
    Framing framing;
    /** The window in coded pixels (the draw's `srcRect`). */
    RectD codedWindow;
  };
  void AddTextDraws(const text::TextRun& run, size_t index, int64_t tUs,
                    std::vector<Draw>* out) const;

  CompositionInput input_;
  int fps_ = 30;
  int width_ = 0;
  int height_ = 0;
  int64_t frameCount_ = 0;
  std::vector<PieceFrames> pieces_;
  /** One per source (0 = the clip): the stage from its colour to the output. */
  std::vector<ColorStageDesc> sourceStages_;
  /** One per source: its upright size. */
  std::vector<std::array<int, 2>> upright_;
  /** One per source: output frames [first, past) where it is shown, per use. */
  std::vector<std::vector<std::array<int64_t, 2>>> spans_;
  /** E24 layers resolved to canvas pixels (box, crop window, mask, border). */
  struct LayerGeometry {
    RectD codedWindow;
    DestTransform dst;
    Mask mask;
    Border border;
  };
  std::vector<LayerGeometry> layerGeometry_;
  std::vector<ColorStageDesc> layerStages_;
  std::vector<ColorStageDesc> overlayStages_;
  ColorStageDesc textStage_;
  std::shared_ptr<const text::TextRunList> textRuns_;
  Rgba background_;
  /** One per plan piece (blank pieces unused). */
  std::vector<PieceGeometry> geometry_;
  /** The blur's sigma in output canvas pixels (`CanvasSpec::blurRadius` scaled to the output). */
  double blurSigma_ = 0;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
