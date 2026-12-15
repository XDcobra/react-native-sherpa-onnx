#include "sherpa-onnx-language-id-init.h"

#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-slid.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveLanguageIdInit(const OptionMap& options, const OptionMap& modelPaths,
                                  LanguageIdEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  LanguageIdEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kLanguageIdInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  LanguageIdModelKind kind = LanguageIdModelKind::kUnknown;
  if (!autoType) {
    kind = ParseLanguageIdModelType(*envelope.modelType);
    if (kind == LanguageIdModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + LanguageIdModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType",
                                  "a custom init needs a concrete modelType: " + LanguageIdModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillLanguageIdModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const LanguageIdValidationResult validation = ValidateLanguageIdPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({LanguageIdModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const LanguageIdDetectResult detect =
        DetectLanguageIdModel(envelope.modelDir, std::nullopt, autoType ? "auto" : LanguageIdModelKindToString(kind),
                              envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == LanguageIdModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no language identification model detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    kind = detect.selectedKind;
    const LanguageIdValidationResult validation = ValidateLanguageIdPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = LanguageIdModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
