#include "sherpa-onnx-enhancement-init.h"

#include "init/SoInitErrors.h"
#include "init/SoModelDirectionMismatch.h"
#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-enhancement.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveEnhancementInit(const OptionMap& options, const OptionMap& modelPaths,
                                   EnhancementEngineConfig* out, bool streaming) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  EnhancementEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kEnhancementInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  EnhancementModelKind kind = EnhancementModelKind::kUnknown;
  if (!autoType) {
    if (auto e = so_init::ParseKindOrError(*envelope.modelType, ParseEnhancementModelType,
                                           EnhancementModelKindChoices, !custom, &kind); e.failed()) {
      return e;
    }
  }

  if (custom) {
    if (autoType) {
      return so_init::CustomNeedsConcreteType(EnhancementModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return so_init::CustomNeedsPaths();
    FillEnhancementModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const EnhancementValidationResult validation = ValidateEnhancementPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({EnhancementModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return so_init::AutoNeedsModelDir();
    const EnhancementDetectResult detect =
        DetectEnhancementModel(envelope.modelDir, std::nullopt, autoType ? "auto" : EnhancementModelKindToString(kind),
                               envelope.quantization.value_or(""));
    if (streaming && (detect.failedStreamingGuard || (detect.ok && !detect.isStreaming))) {
      std::string message = SoModelDirectionMismatchMessage("createStreamingEnhancement", true);
      if (!detect.error.empty()) message += " (" + detect.error + ")";
      return SoInitError::Invalid("modelDir", std::move(message));
    }
    if (!detect.ok || detect.selectedKind == EnhancementModelKind::kUnknown) {
      return so_init::DetectFailed(*envelope.modelDir, detect.error, "enhancement model");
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
