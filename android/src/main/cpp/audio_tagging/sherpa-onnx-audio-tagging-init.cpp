#include "sherpa-onnx-audio-tagging-init.h"

#include "init/SoInitErrors.h"
#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-audio-tagging.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveAudioTaggingInit(const OptionMap& options, const OptionMap& modelPaths,
                                    AudioTaggingEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  AudioTaggingEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kAudioTaggingInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  AudioTaggingModelKind kind = AudioTaggingModelKind::kUnknown;
  if (!autoType) {
    if (auto e = so_init::ParseKindOrError(*envelope.modelType, ParseAudioTaggingModelType,
                                           AudioTaggingModelKindChoices, !custom, &kind); e.failed()) {
      return e;
    }
  }

  if (custom) {
    if (autoType) {
      return so_init::CustomNeedsConcreteType(AudioTaggingModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return so_init::CustomNeedsPaths();
    FillAudioTaggingModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const AudioTaggingValidationResult validation = ValidateAudioTaggingPaths(kind, config.paths, "modelPaths");
    // A missing required custom path is an option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({AudioTaggingModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return so_init::AutoNeedsModelDir();
    const AudioTaggingDetectResult detect =
        DetectAudioTaggingModel(envelope.modelDir, std::nullopt,
                                autoType ? "auto" : AudioTaggingModelKindToString(kind),
                                envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == AudioTaggingModelKind::kUnknown) {
      return so_init::DetectFailed(*envelope.modelDir, detect.error, "audio tagging model");
    }
    kind = detect.selectedKind;
    const AudioTaggingValidationResult validation = ValidateAudioTaggingPaths(kind, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
  }

  config.modelType = AudioTaggingModelKindToString(kind);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
