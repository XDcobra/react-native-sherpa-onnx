#include "sherpa-onnx-vad-init.h"

#include "init/SoInitRequest.h"
#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-vad.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveVadInit(const OptionMap& options, const OptionMap& modelPaths, VadEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  VadEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kVadInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  VadModelKind kind = VadModelKind::kUnknown;
  if (!autoType) {
    kind = ParseVadModelType(*envelope.modelType);
    if (kind == VadModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + VadModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + VadModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    VadModelPaths paths;
    FillVadModelPathsFromStringMap(envelope.modelPaths, paths);
    const VadValidationResult validation = ValidateVadPaths(kind, paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.modelPath = paths.model;
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const VadDetectResult detect = DetectVadModel(envelope.modelDir, std::nullopt,
                                                  autoType ? "auto" : VadModelKindToString(kind),
                                                  envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == VadModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no VAD model detected in " + *envelope.modelDir : detect.error);
    }
    kind = detect.selectedKind;
    if (detect.paths.model.empty()) {
      // A detected model without a model file is never loaded from the directory itself.
      return SoInitError::Of(SoInitErrorKind::kModel, "modelDir",
                             FormatMissingRequiredKeys(VadModelKindDisplayName(kind), *envelope.modelDir, {"model"}));
    }
    config.modelPath = detect.paths.model;
  }

  ApplyDeferredDefaults(kVadInitRows, deferred, kind, &config);
  config.modelType = VadModelKindToString(kind);
  config.bufferSizeSeconds = VadInitDefaults::kBufferSizeSeconds;
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
