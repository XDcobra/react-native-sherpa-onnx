#pragma once

#include <cstdint>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/** A range of the source clip, `[fromUs, toUs)` on the clip timeline. */
struct ExportRange {
  int64_t fromUs = 0;
  int64_t toUs = 0;
};

/** One source range placed on the output timeline. */
struct ExportPiece {
  int64_t srcFromUs = 0;
  int64_t srcToUs = 0;
  /** Output time of `srcFromUs`. The output timeline starts at 0. */
  int64_t outStartUs = 0;

  int64_t durationUs() const { return srcToUs - srcFromUs; }
  int64_t outEndUs() const { return outStartUs + durationUs(); }
};

struct ExportPlan {
  std::vector<ExportPiece> pieces;
  /** Sum of all piece durations: the length of the exported file. */
  int64_t durationUs = 0;
};

/**
 * Places `ranges` back to back on an output timeline that starts at 0, in the
 * order given (ranges may repeat, overlap or go backwards on the source).
 *
 * Each range is clamped to `[clipStartUs, clipEndUs)`. A range that is empty
 * after clamping, has `toUs <= fromUs`, or an empty list fails with
 * `VIDEO_INVALID_ARGUMENT`.
 */
Status BuildExportPlan(const std::vector<ExportRange>& ranges,
                       int64_t clipStartUs, int64_t clipEndUs, ExportPlan* out);

}  // namespace video
}  // namespace sherpa_onnx
