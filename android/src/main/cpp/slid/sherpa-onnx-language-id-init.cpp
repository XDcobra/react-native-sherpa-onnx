#include "sherpa-onnx-language-id-init.h"

#include "init/SoInitErrors.h"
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
    if (auto e = so_init::ParseKindOrError(*envelope.modelType, ParseLanguageIdModelType,
                                           LanguageIdModelKindChoices, !custom, &kind); e.failed()) {
      return e;
    }
  }

  if (custom) {
    if (autoType) {
      return so_init::CustomNeedsConcreteType(LanguageIdModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return so_init::CustomNeedsPaths();
    FillLanguageIdModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const LanguageIdValidationResult validation = ValidateLanguageIdPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({LanguageIdModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return so_init::AutoNeedsModelDir();
    const LanguageIdDetectResult detect =
        DetectLanguageIdModel(envelope.modelDir, std::nullopt, autoType ? "auto" : LanguageIdModelKindToString(kind),
                              envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == LanguageIdModelKind::kUnknown) {
      return so_init::DetectFailed(*envelope.modelDir, detect.error, "language identification model");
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
