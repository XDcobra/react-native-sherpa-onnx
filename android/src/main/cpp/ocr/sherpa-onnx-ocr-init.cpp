#include "sherpa-onnx-ocr-init.h"

#include "init/SoInitErrors.h"
#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-ocr.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveOcrInit(const OptionMap& options, const OptionMap& modelPaths,
                           sherpa_onnx::ocr::OcrEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  sherpa_onnx::ocr::OcrEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kOcrInitRows, options, &config, &deferred); e.failed()) return e;
  config.quantization = envelope.quantization.value_or("");

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  OcrModelKind kind = OcrModelKind::kUnknown;
  if (!autoType) {
    if (auto e = so_init::ParseKindOrError(*envelope.modelType, ParseOcrModelType,
                                           OcrModelKindChoices, !custom, &kind); e.failed()) {
      return e;
    }
  }

  if (custom) {
    if (autoType) {
      return so_init::CustomNeedsConcreteType(OcrModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return so_init::CustomNeedsPaths();
    FillOcrModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const OcrValidationResult validation = ValidateOcrPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    // A custom init without a modelDir works from the folder of its paths.
    config.modelDir = envelope.modelDir.value_or(OcrModelDirFromPaths(config.paths));
    config.detectedModels.push_back({OcrModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return so_init::AutoNeedsModelDir();
    const OcrDetectResult detect = DetectOcrModel(envelope.modelDir, std::nullopt,
                                                  autoType ? "auto" : OcrModelKindToString(kind),
                                                  envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == OcrModelKind::kUnknown) {
      return so_init::DetectFailed(*envelope.modelDir, detect.error, "OCR model");
    }
    kind = detect.selectedKind;
    const OcrValidationResult validation = ValidateOcrPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.modelDir = *envelope.modelDir;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = OcrModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
