#include "sherpa-onnx-separation-init.h"

#include "init/SoInitErrors.h"
#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-separation.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveSeparationInit(const OptionMap& options, const OptionMap& modelPaths,
                                   SeparationEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  SeparationEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kSeparationInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  SeparationModelKind kind = SeparationModelKind::kUnknown;
  if (!autoType) {
    if (auto e = so_init::ParseKindOrError(*envelope.modelType, ParseSeparationModelType,
                                           SeparationModelKindChoices, !custom, &kind); e.failed()) {
      return e;
    }
  }

  if (custom) {
    if (autoType) {
      return so_init::CustomNeedsConcreteType(SeparationModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return so_init::CustomNeedsPaths();
    FillSeparationModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const SeparationValidationResult validation = ValidateSeparationPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({SeparationModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return so_init::AutoNeedsModelDir();
    const SeparationDetectResult detect =
        DetectSeparationModel(envelope.modelDir, std::nullopt, autoType ? "auto" : SeparationModelKindToString(kind),
                               envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == SeparationModelKind::kUnknown) {
      return so_init::DetectFailed(*envelope.modelDir, detect.error, "separation model");
    }
    kind = detect.selectedKind;
    const SeparationValidationResult validation = ValidateSeparationPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = SeparationModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
