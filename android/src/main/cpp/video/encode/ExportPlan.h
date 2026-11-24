#pragma once

#include <cstdint>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * One entry of the output timeline: a range of the source clip,
 * `[fromUs, toUs)` on the clip timeline, or a blank of `blankUs`.
 */
struct ExportRange {
  int64_t fromUs = 0;
  int64_t toUs = 0;
  /**
   * > 0: a blank of this length (black picture, silence from the clip's
   * track); `fromUs` / `toUs` are ignored. 0: a source range.
   */
  int64_t blankUs = 0;
  /**
   * E24 `segments[].source`: 0 = the export's own clip, k >= 1 = source k of
   * the composition (`CompositionInput::sources[k - 1]`). A range then lies on
   * that source's timeline; a blank with a source is a still image shown for
   * `blankUs` (E16).
   */
  int source = 0;

  static ExportRange Blank(int64_t us) {
    ExportRange r;
    r.blankUs = us;
    return r;
  }
  static ExportRange Still(int source, int64_t us) {
    ExportRange r;
    r.blankUs = us;
    r.source = source;
    return r;
  }
  static ExportRange Of(int source, int64_t fromUs, int64_t toUs) {
    ExportRange r;
    r.fromUs = fromUs;
    r.toUs = toUs;
    r.source = source;
    return r;
  }
  bool isBlank() const { return blankUs > 0; }
};

/** One timeline entry placed on the output timeline. */
struct ExportPiece {
  /**
   * No decoded frame: black picture (or, with a `source`, a still image) and
   * silent track audio; `srcFromUs` / `srcToUs` are 0. Timed like a blank.
   */
  bool blank = false;
  /** E24: 0 = the export's clip, k >= 1 = source k (a video range or a still). */
  int source = 0;
  int64_t blankUs = 0;
  int64_t srcFromUs = 0;
  int64_t srcToUs = 0;
  /** Output time where the piece starts. The output timeline starts at 0. */
  int64_t outStartUs = 0;

  int64_t durationUs() const { return blank ? blankUs : srcToUs - srcFromUs; }
  int64_t outEndUs() const { return outStartUs + durationUs(); }
  /** E16: a still image segment (timed like a blank, draws its image). */
  bool still() const { return blank && source > 0; }
};

/**
 * The export puts the plan on whole frames before it encodes: a source piece
 * becomes the edges of the frames whose midpoint lies in its range, a blank
 * whole frames on the output fps grid, and the pieces are laid out again from
 * 0. Output times (overlays, text, sound) are on that snapped timeline.
 */
struct ExportPlan {
  std::vector<ExportPiece> pieces;
  /** Sum of all piece durations: the length of the exported file. */
  int64_t durationUs = 0;

  /** True when at least one piece shows the export's own clip (false: blanks, stills, other sources only). */
  bool hasSource() const;
  bool hasBlank() const;
  /** True when a piece shows a range of source `source` (0 = the export's clip). */
  bool usesSource(int source) const;
};

/** The time range of one source of a composition (E24); `image` for a still. */
struct PlanSourceBounds {
  int64_t startUs = 0;
  int64_t endUs = 0;
  bool image = false;
};

/**
 * Places `ranges` back to back on an output timeline that starts at 0, in the
 * order given (source ranges may repeat, overlap or go backwards on the
 * source; blanks may sit anywhere, also alone).
 *
 * Each source range is clamped to `[clipStartUs, clipEndUs)`. A source range
 * that is empty after clamping or has `toUs <= fromUs`, a blank with
 * `blankUs < 0`, or an empty list fails with `VIDEO_INVALID_ARGUMENT`.
 */
Status BuildExportPlan(const std::vector<ExportRange>& ranges,
                       int64_t clipStartUs, int64_t clipEndUs, ExportPlan* out);

/**
 * The same with ranges of several sources (E24): `sources[0]` is the export's
 * clip, `sources[k]` source k. A range of source k is clamped to its bounds; a
 * blank naming an image source is a still (E16); a range of an image, a still
 * of a video, or a source index outside `sources` fails with
 * `VIDEO_INVALID_ARGUMENT`.
 */
Status BuildCompositionPlan(const std::vector<ExportRange>& ranges,
                            const std::vector<PlanSourceBounds>& sources, ExportPlan* out);

}  // namespace video
}  // namespace sherpa_onnx
