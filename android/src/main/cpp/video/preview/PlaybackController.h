#pragma once

#include "preview/PreviewTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

class PlaybackController {
 public:
  static HandleResult Handle(const ControllerState& state,
                             const PreviewInput& input, int64_t nowMediaUs,
                             int64_t nowNs = 0);

  /**
   * Where a new preview starts: a recording live buffer at its edge minus the
   * target latency (following it) or at its oldest frame, as `live.startAt`
   * says; an offline clip or a finished live buffer at `startAtUs`. Clamped to
   * the seekable range. `state` carries the buffer's range, edge and latency.
   */
  static int64_t StartPosition(const ControllerState& state,
                               const ControllerConfig& config, bool* following);
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
