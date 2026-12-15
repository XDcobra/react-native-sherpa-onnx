#include "sherpa-onnx-speaker-embedding-init.h"

#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-speaker-embedding.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveSpeakerEmbeddingInit(const OptionMap& options, const OptionMap& modelPaths,
                                        SpeakerEmbeddingEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  SpeakerEmbeddingEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kSpeakerEmbeddingInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  SpeakerEmbeddingModelKind kind = SpeakerEmbeddingModelKind::kUnknown;
  if (!autoType) {
    kind = ParseSpeakerEmbeddingModelType(*envelope.modelType);
    if (kind == SpeakerEmbeddingModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + SpeakerEmbeddingModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType",
                                  "a custom init needs a concrete modelType: " + SpeakerEmbeddingModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillSpeakerEmbeddingModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const SpeakerEmbeddingValidationResult validation =
        ValidateSpeakerEmbeddingPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({SpeakerEmbeddingModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const SpeakerEmbeddingDetectResult detect = DetectSpeakerEmbeddingModel(
        envelope.modelDir, std::nullopt, autoType ? "auto" : SpeakerEmbeddingModelKindToString(kind),
        envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == SpeakerEmbeddingModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no speaker embedding model detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    kind = detect.selectedKind;
    const SpeakerEmbeddingValidationResult validation =
        ValidateSpeakerEmbeddingPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = SpeakerEmbeddingModelKindToString(kind);
  *out = std::move(config);
  return {};
}

SoInitError ResolveSpeakerEmbeddingManagerInit(const OptionMap& options, const OptionMap& /*modelPaths*/,
                                               SpeakerEmbeddingManagerConfig* out) {
  OptionReader r(options);
  const std::optional<int32_t> dim = r.int32("dim");
  if (!r.ok()) return SoInitError::Invalid(r.errorKey(), r.error());
  if (!dim.has_value()) return SoInitError::Invalid("dim", "option 'dim' is required");
  if (*dim < 1) return SoInitError::Invalid("dim", "option 'dim' must be at least 1");
  out->dim = *dim;
  return {};
}

}  // namespace sherpaonnx
