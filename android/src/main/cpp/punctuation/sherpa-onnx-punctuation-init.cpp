#include "sherpa-onnx-punctuation-init.h"

#include "init/SoInitRequest.h"
#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-punctuation.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sherpaonnx {
namespace {

/** What the model choice of an init resolved to. */
struct ResolvedModel {
  PunctuationModelPaths paths;
  std::vector<DetectedModel> detectedModels;
};

/**
 * The model of an init for the engine that runs `expected`: the kind check, then the custom path
 * validation or the detection of an auto init (the quantization included). A missing required
 * custom path is an option the caller can fix (kInvalidOption); a detection that does not find the
 * model is kDetect, a detected model without its file kModel.
 */
SoInitError ResolveModel(const SoInitRequest& envelope, PunctuationModelKind expected, ResolvedModel* out) {
  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  const std::string expectedName = PunctuationModelKindToString(expected);
  if (!autoType && ParsePunctuationModelType(*envelope.modelType) != expected) {
    return SoInitError::Invalid("modelType", "option 'modelType' must be " + expectedName + (custom ? "" : " (or auto)"));
  }

  ResolvedModel resolved;
  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + expectedName);
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    FillPunctuationModelPathsFromStringMap(envelope.modelPaths, resolved.paths);
    const PunctuationValidationResult validation = ValidatePunctuationPaths(expected, resolved.paths, "modelPaths");
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    resolved.detectedModels.push_back({expectedName, "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const PunctuationDetectResult detect =
        DetectPunctuationModel(envelope.modelDir, std::nullopt, expectedName, envelope.quantization.value_or(""));
    if (!detect.ok) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no " + expectedName + " punctuation model detected in " + *envelope.modelDir
                                                  : detect.error);
    }
    // The online engine needs the streaming layout; the offline one a CT-Transformer.
    if (detect.selectedKind != expected ||
        (expected == PunctuationModelKind::kCnnBilstm && !detect.isStreaming)) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             "the punctuation engine needs " + expectedName + "; native detect reported " +
                                 PunctuationModelKindToString(detect.selectedKind));
    }
    const PunctuationValidationResult validation = ValidatePunctuationPaths(expected, detect.paths, *envelope.modelDir);
    if (!validation.ok) return SoInitError::Of(SoInitErrorKind::kModel, "modelDir", validation.error);
    resolved.paths = detect.paths;
    resolved.detectedModels = detect.detectedModels;
  }
  *out = std::move(resolved);
  return {};
}

}  // namespace

SoInitError ResolvePunctuationOfflineInit(const OptionMap& options, const OptionMap& modelPaths,
                                          PunctuationOfflineEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  PunctuationOfflineEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kPunctuationOfflineInitRows, options, &config, &deferred); e.failed()) return e;
  ResolvedModel model;
  if (SoInitError e = ResolveModel(envelope, PunctuationModelKind::kCtTransformer, &model); e.failed()) return e;
  config.ctTransformerPath = model.paths.ct_transformer;
  config.detectedModels = std::move(model.detectedModels);
  config.modelType = PunctuationModelKindToString(PunctuationModelKind::kCtTransformer);
  *out = std::move(config);
  return {};
}

SoInitError ResolvePunctuationOnlineInit(const OptionMap& options, const OptionMap& modelPaths,
                                         PunctuationOnlineEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  PunctuationOnlineEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kPunctuationOnlineInitRows, options, &config, &deferred); e.failed()) return e;
  ResolvedModel model;
  if (SoInitError e = ResolveModel(envelope, PunctuationModelKind::kCnnBilstm, &model); e.failed()) return e;
  config.cnnBilstmPath = model.paths.cnn_bilstm;
  config.bpeVocabPath = model.paths.bpe_vocab;
  config.detectedModels = std::move(model.detectedModels);
  config.modelType = PunctuationModelKindToString(PunctuationModelKind::kCnnBilstm);
  *out = std::move(config);
  return {};
}

}  // namespace sherpaonnx
