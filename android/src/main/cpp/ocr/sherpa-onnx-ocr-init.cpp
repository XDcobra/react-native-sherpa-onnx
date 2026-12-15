#include "sherpa-onnx-ocr-init.h"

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
    kind = ParseOcrModelType(*envelope.modelType);
    if (kind == OcrModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + OcrModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + OcrModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillOcrModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const OcrValidationResult validation = ValidateOcrPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    // A custom init without a modelDir works from the folder of its paths.
    config.modelDir = envelope.modelDir.value_or(OcrModelDirFromPaths(config.paths));
    config.detectedModels.push_back({OcrModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const OcrDetectResult detect = DetectOcrModel(envelope.modelDir, std::nullopt,
                                                  autoType ? "auto" : OcrModelKindToString(kind),
                                                  envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == OcrModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no OCR model detected in " + *envelope.modelDir : detect.error);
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
