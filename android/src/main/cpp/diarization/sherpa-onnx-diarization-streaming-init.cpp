#include "sherpa-onnx-diarization-streaming-init.h"

#include "init/SoRequiredPaths.h"

#include <string>
#include <utility>
#include <vector>

namespace sherpaonnx {

SoInitError ResolveStreamingDiarizationInit(const OptionMap& options, StreamingDiarizationEngineConfig* out) {
  StreamingDiarizationEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kStreamingDiarizationInitRows, options, &config, &deferred); e.failed()) return e;
  if (config.modelPath.empty()) {
    return SoInitError::Invalid("model", FormatMissingRequiredKeys("streaming diarization", "options", {"model"}));
  }
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
