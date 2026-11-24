#pragma once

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

/** Per-piece look (E23 framing, E24 source, E25 colour). Defaults are today's export. */
struct PieceLook {
  /** E24 `segments[].source`: 0 = the main source, k >= 1 = `sources[k - 1]`. */
  int sourceIndex = 0;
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

/** E24 layer (declared; the builder rejects layers until P7). */
struct LayerInput {
  int sourceIndex = 1;
  int64_t fromUs = 0;
  int64_t toUs = 0;
  int64_t sourceInUs = 0;
  /** Box in canvas fractions; height follows the aspect. */
  double cx = 0.5;
  double cy = 0.5;
  double w = 1.0;
  double rotationDeg = 0;
  std::optional<RectD> crop;
  Mask mask;
  Border border;
  double opacity = 1.0;
  int z = 1;
  ColorOps colour;
};

/** E23 canvas (declared beyond today's default). */
struct CanvasSpec {
  /** 0 x 0: the export's size (the upright clip, `maxSide`, even). */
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
   * E24: further sources (videos or stills), named by `sourceIndex` k >= 1 of
   * layers and piece looks as `sources[k - 1]`. Each video gets its own decode
   * session. Declared; rejected until P7.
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

/** One frame of the output timeline. */
struct OutputFrame {
  int64_t index = -1;
  int64_t outPtsUs = 0;
  int piece = -1;
  bool blank = false;
  /** Source pieces: presentation index on the source timeline, and its pts. */
  int64_t sourceFrame = -1;
  int64_t sourcePtsUs = 0;
};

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
   * (further sources, stills, layers, canvas size / blur, framing other than
   * `Stretch`, colour operations), or texts without a text rasteriser.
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

 private:
  struct PieceFrames {
    int64_t firstOutFrame = 0;
    int64_t count = 0;
    /** Source pieces: first kept presentation index. */
    int64_t firstSource = 0;
  };

  Status FrameInPiece(size_t piece, int64_t k, OutputFrame* out) const;
  Draw MainDraw(const OutputFrame& frame) const;
  void AddTextDraws(const text::TextRun& run, size_t index, int64_t tUs,
                    std::vector<Draw>* out) const;

  CompositionInput input_;
  int fps_ = 30;
  int width_ = 0;
  int height_ = 0;
  int64_t frameCount_ = 0;
  std::vector<PieceFrames> pieces_;
  ColorStageDesc mainStage_;
  std::vector<ColorStageDesc> overlayStages_;
  ColorStageDesc textStage_;
  std::shared_ptr<const text::TextRunList> textRuns_;
  Rgba background_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
