#include "sherpa-onnx-enhancement-init.h"

#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-enhancement.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveEnhancementInit(const OptionMap& options, const OptionMap& modelPaths,
                                   EnhancementEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  EnhancementEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kEnhancementInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  EnhancementModelKind kind = EnhancementModelKind::kUnknown;
  if (!autoType) {
    kind = ParseEnhancementModelType(*envelope.modelType);
    if (kind == EnhancementModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + EnhancementModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType",
                                  "a custom init needs a concrete modelType: " + EnhancementModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillEnhancementModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const EnhancementValidationResult validation = ValidateEnhancementPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({EnhancementModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const EnhancementDetectResult detect =
        DetectEnhancementModel(envelope.modelDir, std::nullopt, autoType ? "auto" : EnhancementModelKindToString(kind),
                               envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == EnhancementModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no enhancement model detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    kind = detect.selectedKind;
    const EnhancementValidationResult validation = ValidateEnhancementPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = EnhancementModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
