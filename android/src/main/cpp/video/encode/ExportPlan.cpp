#include "encode/ExportPlan.h"

#include <algorithm>
#include <string>

namespace sherpa_onnx {
namespace video {

bool ExportPlan::hasSource() const {
  return std::any_of(pieces.begin(), pieces.end(),
                     [](const ExportPiece& p) { return !p.blank; });
}

bool ExportPlan::hasBlank() const {
  return std::any_of(pieces.begin(), pieces.end(),
                     [](const ExportPiece& p) { return p.blank; });
}

Status BuildExportPlan(const std::vector<ExportRange>& ranges,
                       int64_t clipStartUs, int64_t clipEndUs, ExportPlan* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "export plan");
  }
  *out = ExportPlan{};
  if (ranges.empty()) {
    return Status::Fail(kErrInvalidArgument, "segments must not be empty");
  }
  if (clipEndUs <= clipStartUs) {
    return Status::Fail(kErrInvalidArgument, "empty timeline");
  }
  int64_t cursor = 0;
  for (size_t i = 0; i < ranges.size(); ++i) {
    const ExportRange& r = ranges[i];
    ExportPiece piece;
    piece.outStartUs = cursor;
    if (r.blankUs < 0) {
      return Status::Fail(kErrInvalidArgument,
                          "segment " + std::to_string(i) +
                              ": blankUs must be greater than 0");
    }
    if (r.isBlank()) {
      // A blank is output time only: the clip bounds do not apply.
      piece.blank = true;
      piece.blankUs = r.blankUs;
    } else {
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
