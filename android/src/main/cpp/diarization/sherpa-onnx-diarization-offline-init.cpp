#include "sherpa-onnx-diarization-offline-init.h"

#include "init/SoRequiredPaths.h"

#include <string>
#include <utility>
#include <vector>

namespace sherpaonnx {

SoInitError ResolveDiarizationInit(const OptionMap& options, DiarizationEngineConfig* out) {
  DiarizationEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kDiarizationInitRows, options, &config, &deferred); e.failed()) return e;

  // A hop of 0 (the documented "omitted") takes the default; the engine needs (0, 1].
  if (config.windowShiftRatio == 0.f) config.windowShiftRatio = DiarizationInitDefaults::kWindowShiftRatio;

  // The two model files are required (the TS layer resolves a model source to its file). A
  // missing one is an option the caller can fix: the same as the TS validation.
  std::vector<std::string> missing;
  if (config.segmentationModel.empty()) missing.emplace_back("segmentationModel");
  if (config.embeddingModel.empty()) missing.emplace_back("embeddingModel");
  if (!missing.empty()) {
    return SoInitError::Invalid(missing.front(), FormatMissingRequiredKeys("diarization", "options", missing));
  }
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
