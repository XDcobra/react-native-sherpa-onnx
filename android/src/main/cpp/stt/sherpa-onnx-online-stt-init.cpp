#include "sherpa-onnx-online-stt-init.h"

#include "init/SoInitRequest.h"
#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-qnn-pack-info.h"
#include "sherpa-onnx-stt-modeling-unit.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-stt-qnn.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sherpaonnx {

using namespace model_detect;

namespace {

/** The files of an online model directory by the role of `modelType`; empty when they are missing. */
std::unordered_map<std::string, std::string> ScanOnlineModelPaths(const std::string& modelDir,
                                                                  const std::string& modelType,
                                                                  const std::string& quantization) {
  std::unordered_map<std::string, std::string> out;
  const int kMaxDepth = 4;
  std::vector<FileEntry> files = ListFilesRecursive(modelDir, kMaxDepth);

  auto firstOnnx = [&files, &quantization](const std::vector<std::string>& tokens) -> std::string {
    return FindOnnxByAnyToken(files, tokens, quantization);
  };
  std::string tokensPath = FindFileEndingWith(files, "tokens.txt");

  if (modelType == "transducer" || modelType == "nemo_transducer") {
    std::string enc = firstOnnx({"encoder"});
    std::string dec = firstOnnx({"decoder"});
    std::string join = firstOnnx({"joiner"});
    if (enc.empty() || dec.empty() || join.empty()) {
      // A streaming QNN context-binary pack: encoder.bin, decoder.bin, joiner.bin (the same pack
      // finder as the detection). Its ONNX slots stay empty.
      const QnnPackInfo pack = FindQnnPack(files, modelDir);
      const SttQnnPaths roles = QnnPackRolePaths(pack);
      if (!pack.Found() || roles.encoder.empty() || roles.decoder.empty() || roles.joiner.empty()) {
        return {};
      }
      out["qnnEncoder"] = roles.encoder;
      out["qnnDecoder"] = roles.decoder;
      out["qnnJoiner"] = roles.joiner;
      out["tokens"] = tokensPath;
      return out;
    }
    out["encoder"] = enc;
    out["decoder"] = dec;
    out["joiner"] = join;
    out["tokens"] = tokensPath;
    // Optional: lets a BPE modelingUnit tokenize hotwords without an explicit bpeVocab.
    std::string bpeVocab = FindFileByName(files, "bpe.vocab");
    if (!bpeVocab.empty()) out["bpeVocab"] = bpeVocab;
    return out;
  }
  if (modelType == "paraformer") {
    std::string enc = firstOnnx({"encoder"});
    std::string dec = firstOnnx({"decoder"});
    if (enc.empty() || dec.empty()) return {};
    out["encoder"] = enc;
    out["decoder"] = dec;
    out["tokens"] = tokensPath;
    return out;
  }
  if (modelType == "zipformer2_ctc" || modelType == "nemo_ctc" || modelType == "tone_ctc") {
    std::string modelPath = firstOnnx({"model"});
    if (modelPath.empty()) {
      std::vector<std::string> exclude = {"encoder", "decoder", "joiner", "vocoder", "acoustic", "embedding", "llm"};
      modelPath = FindLargestOnnxExcludingTokens(files, exclude);
    }
    if (modelPath.empty()) return {};
    out["model"] = modelPath;
    out["tokens"] = tokensPath;
    return out;
  }
  return {};
}

std::unordered_map<std::string, std::string> PathsToMap(const OnlineSttModelPaths& paths) {
  std::unordered_map<std::string, std::string> out = {
      {"encoder", paths.encoder}, {"decoder", paths.decoder}, {"joiner", paths.joiner},
      {"tokens", paths.tokens},   {"model", paths.model},     {"bpeVocab", paths.bpeVocab},
  };
  if (!paths.qnn.Empty()) {
    out["qnnEncoder"] = paths.qnn.encoder;
    out["qnnDecoder"] = paths.qnn.decoder;
    out["qnnJoiner"] = paths.qnn.joiner;
  }
  return out;
}

std::string PathOf(const std::unordered_map<std::string, std::string>& paths, const char* key) {
  const auto it = paths.find(key);
  return it == paths.end() ? std::string() : it->second;
}

}  // namespace

SoInitError ResolveOnlineSttInit(const OptionMap& options, const OptionMap& modelPaths, OnlineSttEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  OnlineSttEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kOnlineSttInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  // An unset or blank type is the default; "auto" is not a streaming type (the TS API resolves it).
  const std::string requested = envelope.modelType.value_or(OnlineSttInitDefaults::kModelType);
  const OnlineSttModelKind kind = ParseOnlineSttModelType(requested);
  if (kind == OnlineSttModelKind::kUnknown) {
    return SoInitError::Invalid("modelType", "option 'modelType' must be " + OnlineSttModelKindChoices());
  }
  const std::string modelType = OnlineSttModelKindToString(kind);

  SttQnnPaths qnn;
  if (custom) {
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    OnlineSttModelPaths paths;
    FillOnlineSttModelPathsFromStringMap(envelope.modelPaths, paths);
    const OnlineSttValidationResult validation = ValidateOnlineSttPaths(kind, paths, "modelPaths");
    // A missing required custom path (a QNN set mixed with ONNX keys or missing a role too) is an
    // option the caller can fix: the same as the TS validation.
    if (!validation.ok) return SoInitError::Invalid("modelPaths", validation.error);
    config.paths = PathsToMap(paths);
    qnn = paths.qnn;
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    const std::string& modelDir = *envelope.modelDir;
    if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             "Model directory does not exist or is not a directory: " + modelDir);
    }
    config.paths = ScanOnlineModelPaths(modelDir, modelType, envelope.quantization.value_or(""));
    if (config.paths.empty()) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             "Unsupported or invalid online STT model type or missing files: " + modelType);
    }
    config.modelDir = modelDir;
    qnn.encoder = PathOf(config.paths, "qnnEncoder");
    qnn.decoder = PathOf(config.paths, "qnnDecoder");
    qnn.joiner = PathOf(config.paths, "qnnJoiner");
  }
  // The value checks of the hotwords tokenization, before an engine is released or loaded: the
  // explicit bpeVocab wins over the one of the model paths.
  {
    const std::string vocab = !config.bpeVocab.empty() ? config.bpeVocab : PathOf(config.paths, "bpeVocab");
    if (const auto unitError = CheckHotwordsModelingUnit(config.modelingUnit, !config.hotwordsFile.empty(),
                                                         PathOf(config.paths, "tokens"), vocab)) {
      return SoInitError::Invalid(unitError->key, unitError->message);
    }
  }
  // Context binaries that are no files fail here, before an engine is released or loaded.
  if (!qnn.Empty()) {
    const std::string files = CheckSttQnnFiles(OnlineSttQnnRoles(kind), qnn);
    if (!files.empty()) return SoInitError::Invalid(custom ? "modelPaths" : "modelDir", files);
  }
  config.custom = custom;
  config.kind = kind;
  config.modelType = modelType;
  *out = std::move(config);
  return {};
}

SoInitError OnlineSttLoadError(const OnlineSttInitResult& result) {
  const std::string message = result.error.empty() ? "Streaming STT engine load failed" : result.error;
  // The QNN file rule of the load: the same invalid path an init finds before it.
  if (result.errorCode == kSttErrorInvalidArgument) return SoInitError::Invalid("modelPaths", message);
  return SoLoadError(result.errorCode == kSttErrorOutOfMemory, result.providerFailed, message);
}

}  // namespace sherpaonnx
