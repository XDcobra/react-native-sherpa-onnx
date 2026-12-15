#include "sherpa-onnx-alignment-init.h"

#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-alignment.h"

#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveAlignmentInit(const OptionMap& options, const OptionMap& modelPaths,
                                 AlignmentEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  AlignmentEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kAlignmentInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  // No model folder and no model paths: an engine without a model (no detection, nothing to load).
  if (!custom && !envelope.modelDir.has_value() && envelope.modelPaths.empty()) {
    // A model-specific option without a model would be silently dropped: name it instead.
    if (envelope.modelType.has_value() && !model_kinds::IsAutoModelType(*envelope.modelType)) {
      return SoInitError::Invalid("modelType", "option 'modelType' needs modelDir (an engine without a model has no kind)");
    }
    if (envelope.quantization.has_value()) {
      return SoInitError::Invalid("quantization", "option 'quantization' needs modelDir (an engine without a model has no files)");
    }
    *out = std::move(config);
    return {};
  }
  config.quantization = envelope.quantization.value_or("");

  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  AlignmentModelKind kind = AlignmentModelKind::kUnknown;
  if (!autoType) {
    kind = ParseAlignmentModelType(*envelope.modelType);
    if (kind == AlignmentModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + AlignmentModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType",
                                  "a custom init needs a concrete modelType: " + AlignmentModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    AlignmentModelPaths paths;
    FillAlignmentModelPathsFromStringMap(envelope.modelPaths, paths);
    const AlignmentValidationResult validation = ValidateAlignmentPaths(kind, paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.modelPath = paths.model;
    config.vocabPath = paths.vocab;
    config.modelDir = envelope.modelDir.value_or("");
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const AlignmentDetectResult detect = DetectAlignmentModel(
        *envelope.modelDir, autoType ? "auto" : AlignmentModelKindToString(kind), envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == AlignmentModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no alignment model detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    kind = detect.selectedKind;
    const AlignmentValidationResult validation = ValidateAlignmentPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.modelPath = detect.paths.model;
    config.vocabPath = detect.paths.vocab;
    config.modelDir = *envelope.modelDir;
  }

  config.hasModel = true;
  config.modelType = AlignmentModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
