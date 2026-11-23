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

  static ExportRange Blank(int64_t us) {
    ExportRange r;
    r.blankUs = us;
    return r;
  }
  bool isBlank() const { return blankUs > 0; }
};

/** One timeline entry placed on the output timeline. */
struct ExportPiece {
  /** Black picture and silent track audio; `srcFromUs` / `srcToUs` are 0. */
  bool blank = false;
  int64_t blankUs = 0;
  int64_t srcFromUs = 0;
  int64_t srcToUs = 0;
  /** Output time where the piece starts. The output timeline starts at 0. */
  int64_t outStartUs = 0;

  int64_t durationUs() const { return blank ? blankUs : srcToUs - srcFromUs; }
  int64_t outEndUs() const { return outStartUs + durationUs(); }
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

  /** True when at least one piece shows the clip (false: blanks only). */
  bool hasSource() const;
  bool hasBlank() const;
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

}  // namespace video
}  // namespace sherpa_onnx
