#include "encode/ExportPlan.h"

#include <algorithm>
#include <string>

namespace sherpa_onnx {
namespace video {

bool ExportPlan::hasSource() const { return usesSource(0); }

bool ExportPlan::usesSource(int source) const {
  return std::any_of(pieces.begin(), pieces.end(), [source](const ExportPiece& p) {
    return !p.blank && p.source == source;
  });
}

bool ExportPlan::hasBlank() const {
  return std::any_of(pieces.begin(), pieces.end(),
                     [](const ExportPiece& p) { return p.blank; });
}

Status BuildExportPlan(const std::vector<ExportRange>& ranges,
                       int64_t clipStartUs, int64_t clipEndUs, ExportPlan* out) {
  PlanSourceBounds clip;
  clip.startUs = clipStartUs;
  clip.endUs = clipEndUs;
  return BuildCompositionPlan(ranges, {clip}, out);
}

Status BuildCompositionPlan(const std::vector<ExportRange>& ranges,
                            const std::vector<PlanSourceBounds>& sources, ExportPlan* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "export plan");
  }
  *out = ExportPlan{};
  if (ranges.empty()) {
    return Status::Fail(kErrInvalidArgument, "segments must not be empty");
  }
  if (sources.empty()) {
    return Status::Fail(kErrInvalidArgument, "export plan without a clip");
  }
  int64_t cursor = 0;
  for (size_t i = 0; i < ranges.size(); ++i) {
    const ExportRange& r = ranges[i];
    ExportPiece piece;
    piece.outStartUs = cursor;
    piece.source = r.source;
    if (r.blankUs < 0) {
      return Status::Fail(kErrInvalidArgument,
                          "segment " + std::to_string(i) +
                              ": blankUs must be greater than 0");
    }
    if (r.source < 0 || static_cast<size_t>(r.source) >= sources.size()) {
      return Status::Fail(kErrInvalidArgument, "segment " + std::to_string(i) +
                                                   ": source " + std::to_string(r.source) +
                                                   " does not exist");
    }
    const PlanSourceBounds& b = sources[static_cast<size_t>(r.source)];
    if (r.isBlank()) {
      // A blank (or a still) is output time only: the clip bounds do not apply.
      if (r.source > 0 && !b.image) {
        return Status::Fail(kErrInvalidArgument, "segment " + std::to_string(i) +
                                                     ": a video source needs fromUs / toUs");
      }
      piece.blank = true;
      piece.blankUs = r.blankUs;
    } else {
      if (b.image) {
        return Status::Fail(kErrInvalidArgument, "segment " + std::to_string(i) +
                                                     ": an image source needs durationUs");
      }
      if (b.endUs <= b.startUs) {
        return Status::Fail(kErrInvalidArgument, "empty timeline");
      }
      const int64_t clipStartUs = b.startUs;
      const int64_t clipEndUs = b.endUs;
      if (r.toUs <= r.fromUs) {
        return Status::Fail(kErrInvalidArgument,
                            "segment " + std::to_string(i) +
                                ": toUs must be greater than fromUs");
      }
      const int64_t from = std::max(r.fromUs, clipStartUs);
      const int64_t to = std::min(r.toUs, clipEndUs);
      if (to <= from) {
        return Status::Fail(kErrInvalidArgument,
                            "segment " + std::to_string(i) +
                                " lies outside the clip");
      }
      piece.srcFromUs = from;
      piece.srcToUs = to;
    }
    cursor += piece.durationUs();
    out->pieces.push_back(piece);
  }
  out->durationUs = cursor;
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
