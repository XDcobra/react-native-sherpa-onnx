#include "sherpa-onnx-stt-init.h"

#include "init/SoInitRequest.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-stt-text-options.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-validate-stt.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

SoInitError ResolveSttInit(const OptionMap& options, const OptionMap& modelPaths,
                           const SttModelOptionBlocks& modelOptions, SttEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  SttEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kSttInitRows, options, &config, &deferred); e.failed()) return e;
  std::string modelOptionsError;
  if (!ParseSttModelOptions(modelOptions, &config.modelOptions, &modelOptionsError)) {
    return SoInitError::Invalid("modelOptions", modelOptionsError);
  }

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  SttModelKind kind = SttModelKind::kUnknown;
  if (!autoType) {
    kind = ParseSttModelType(*envelope.modelType);
    if (kind == SttModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + SttModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }

  config.custom = custom;
  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + SttModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillSttModelPathsFromStringMap(envelope.modelPaths, config.paths);
    const SttValidationResult validation = ValidateSttPaths(kind, config.paths, "modelPaths");
    // A missing required custom path (a QNN set mixed with ONNX keys or missing a role too) is an
    // option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.detectedModels.push_back({SttModelKindToString(kind), "custom"});
    config.modelType = SttModelKindToString(kind);
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const SttDetectResult detect =
        DetectSttModel(envelope.modelDir, std::nullopt, autoType ? std::string("auto") : SttModelKindToString(kind),
                       envelope.quantization.value_or(""), config.debug);
    if (!detect.ok || detect.selectedKind == SttModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "No compatible model type detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    kind = detect.selectedKind;
    config.paths = detect.paths;
    config.detectedModels = detect.detectedModels;
    config.modelDir = *envelope.modelDir;
    config.modelType = detect.detectedModels.empty() ? std::string(SttModelKindToString(kind))
                                                     : detect.detectedModels[0].type;
  }
  // Value and kind checks of the options, before an engine is released or loaded (the load keeps
  // only what needs the model files' metadata).
  if (!OfflineConfigSupportsKind(kind)) {
    return custom ? SoInitError::Invalid("modelType", "Unsupported custom STT model kind: " +
                                                          std::string(SttModelKindToString(kind)))
                  : SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                                    "No compatible model type detected in " + config.modelDir);
  }
  if (const auto textError =
          CheckSttTextOptions(kind, config.paths, config.hotwordsFile, config.modelingUnit, config.bpeVocab)) {
    return SoInitError::Invalid(textError->key, textError->message);
  }
  // Context binaries that are no files fail here, before an engine is released or loaded.
  if (!config.paths.qnn.Empty()) {
    const std::string files = CheckSttQnnFiles(SttQnnRoles(kind), config.paths.qnn);
    if (!files.empty()) return SoInitError::Invalid(custom ? "modelPaths" : "modelDir", files);
  }
  config.kind = kind;
  *out = std::move(config);
  return {};
}

SoInitError SttLoadError(const SttInitializeResult& result) {
  const std::string message = result.error.empty() ? "STT engine load failed" : result.error;
  // The QNN file rule of the load: the same invalid path an init finds before it.
  if (result.errorCode == kSttErrorInvalidArgument) return SoInitError::Invalid("modelPaths", message);
  return SoLoadError(result.errorCode == kSttErrorOutOfMemory, result.providerFailed, message);
}

SoInitError ResolveSttSetConfig(const OptionMap& options, SttRuntimeConfigOptions* out) {
  OptionReader r(options);
  SttRuntimeConfigOptions o;
  if (const std::optional<std::string> v = so_init::TrimmedOrUnset(r.str("decodingMethod"))) o.decoding_method = *v;
  // A count below 1 is "the default" (the engine keeps its value), as for the init rows.
  if (const std::optional<int32_t> v = r.int32("maxActivePaths"); v.has_value() && *v >= 1) o.max_active_paths = *v;
  if (const std::optional<std::string> v = r.str("hotwordsFile")) o.hotwords_file = so_init::Trimmed(*v);
  o.hotwords_score = r.float32("hotwordsScore");
  o.blank_penalty = r.float32("blankPenalty");
  if (const std::optional<std::string> v = r.str("ruleFsts")) o.rule_fsts = so_init::Trimmed(*v);
  if (const std::optional<std::string> v = r.str("ruleFars")) o.rule_fars = so_init::Trimmed(*v);
  if (!r.ok()) return SoInitError::Invalid(r.errorKey(), r.error());
  *out = std::move(o);
  return {};
}

}  // namespace sherpaonnx
