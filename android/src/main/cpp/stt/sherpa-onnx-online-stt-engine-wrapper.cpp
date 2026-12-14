/**
 * sherpa-onnx-online-stt-engine-wrapper.cpp
 *
 * Shared CXX OnlineRecognizer wrapper for streaming STT (Android + iOS).
 * Scans model directory, builds config, manages recognizer and streams.
 */

#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "sherpa-onnx-online-stt-result-json.h"
#include "../ort/OomInjection.h"

#include <cmath>
#include "sherpa-onnx-stt-modeling-unit.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "onnx-model-metadata.h"
#include "sherpa-onnx-validate-online-stt.h"
#include "sherpa-onnx-stt-online-guard.h"
#include "sherpa-onnx-qnn-pack-info.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-stt-qnn-config.h"
#include "sherpa-onnx-stt-config-capture.h"
#include "ort/QnnRuntime.h"

#include "sherpa-onnx/c-api/cxx-api.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#ifdef __ANDROID__
#include <android/log.h>
#define LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:online-stt", __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:online-stt", __VA_ARGS__)
#elif defined(__APPLE__)
#define LOGI(...)                                                          \
  do {                                                                     \
    std::fprintf(stderr, "[SherpaOnnx:online-stt] ");                      \
    std::fprintf(stderr, __VA_ARGS__);                                     \
    std::fprintf(stderr, "\n");                                            \
  } while (0)
#define LOGE(...) LOGI(__VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

namespace sherpaonnx {

using namespace model_detect;

int32_t OnlineSttCtcEncoderChunkFrames(const std::string& modelType, const std::string& modelPath) {
  if (modelType != "zipformer2_ctc" && modelType != "nemo_ctc") return 0;
  return sherpaonnx::model_detect::ReadOnnxMetadataInt(
      modelPath, modelType == "zipformer2_ctc" ? "T" : "window_size", 0);
}

namespace {

/** Scan model directory for online model type; returns paths map. */
std::unordered_map<std::string, std::string> scanOnlineModelPaths(
    const std::string& modelDir, const std::string& modelType) {
  std::unordered_map<std::string, std::string> out;
  const int kMaxDepth = 4;
  std::vector<FileEntry> files = ListFilesRecursive(modelDir, kMaxDepth);

  auto firstOnnx = [&files](const std::vector<std::string>& tokens) -> std::string {
    return FindOnnxByAnyToken(files, tokens, std::nullopt);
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
      if (pack.chunkMs) out["qnnChunkMs"] = std::to_string(*pack.chunkMs);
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
  if (modelType == "zipformer2_ctc" || modelType == "nemo_ctc" ||
      modelType == "tone_ctc") {
    std::string modelPath = firstOnnx({"model"});
    if (modelPath.empty()) {
      std::vector<std::string> exclude = {
          "encoder", "decoder", "joiner", "vocoder", "acoustic", "embedding",
          "llm"};
      modelPath = FindLargestOnnxExcludingTokens(files, exclude);
    }
    if (modelPath.empty()) return {};
    out["model"] = modelPath;
    out["tokens"] = tokensPath;
    return out;
  }
  return {};
}

static std::unordered_map<std::string, std::string> onlinePathsToMap(
    const OnlineSttModelPaths& paths) {
  std::unordered_map<std::string, std::string> out = {
      {"encoder", paths.encoder},
      {"decoder", paths.decoder},
      {"joiner", paths.joiner},
      {"tokens", paths.tokens},
      {"model", paths.model},
      {"bpeVocab", paths.bpeVocab},
  };
  if (!paths.qnn.Empty()) {
    out["qnnEncoder"] = paths.qnn.encoder;
    out["qnnDecoder"] = paths.qnn.decoder;
    out["qnnJoiner"] = paths.qnn.joiner;
  }
  return out;
}

static std::string mapValue(const std::unordered_map<std::string, std::string>& paths,
                            const char* key) {
  auto it = paths.find(key);
  return it == paths.end() ? std::string() : it->second;
}

/** The QNN role group of the paths map (empty when the paths are ONNX files). */
static SttQnnPaths qnnPathsOf(const std::unordered_map<std::string, std::string>& paths) {
  SttQnnPaths q;
  q.encoder = mapValue(paths, "qnnEncoder");
  q.decoder = mapValue(paths, "qnnDecoder");
  q.joiner = mapValue(paths, "qnnJoiner");
  return q;
}

/**
 * Sets how hotwords are tokenized. A non-empty `bpeVocab` wins over the one in `paths`; the one in
 * `paths` (custom config or found in the model directory) is used only for a BPE modeling unit.
 * Returns false with `error` set when the unit is unknown or its BPE vocabulary is missing.
 */
static bool applyHotwordsModelingUnit(
    const std::unordered_map<std::string, std::string>& paths,
    const std::string& requestedUnit, const std::string& bpeVocab,
    bool hasHotwords, sherpa_onnx::cxx::OnlineModelConfig& modelConfig,
    std::string& error) {
  if (!bpeVocab.empty()) {
    modelConfig.bpe_vocab = bpeVocab;
  }
  std::string modelingUnit = requestedUnit;
  if (modelingUnit.empty() && hasHotwords) {
    // No unit given: follow the model, so English BPE models tokenize hotwords as BPE.
    auto it = paths.find("bpeVocab");
    const std::string& vocab = !modelConfig.bpe_vocab.empty() || it == paths.end()
                                   ? modelConfig.bpe_vocab
                                   : it->second;
    modelingUnit = AutoHotwordsModelingUnit(modelConfig.tokens, vocab);
  }
  if (modelingUnit.empty()) {
    return true;
  }
  const bool needsBpe =
      modelingUnit == "bpe" || modelingUnit == "cjkchar+bpe";
  if (!needsBpe && modelingUnit != "cjkchar") {
    error =
        "STT_MODELING_UNIT_INVALID: modelingUnit must be 'cjkchar', 'bpe' or "
        "'cjkchar+bpe', got '" +
        modelingUnit + "'";
    return false;
  }
  if (needsBpe && modelConfig.bpe_vocab.empty()) {
    auto it = paths.find("bpeVocab");
    if (it != paths.end()) modelConfig.bpe_vocab = it->second;
  }
  if (needsBpe && modelConfig.bpe_vocab.empty()) {
    error = "STT_BPE_VOCAB_REQUIRED: modelingUnit '" + modelingUnit +
            "' needs bpeVocab (the model's bpe.vocab); none was given or "
            "found in the model directory";
    return false;
  }
  modelConfig.modeling_unit = modelingUnit;
  return true;
}

static bool GuardOnlineTransducerPaths(
    const std::unordered_map<std::string, std::string>& paths,
    std::string& error, int32_t& encoderChunkFrames) {
  SttModelPaths p;
  p.encoder = paths.at("encoder");
  p.decoder = paths.at("decoder");
  p.joiner = paths.at("joiner");
  const auto guard =
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(p, "");
  if (!guard.passed) {
    error = "streaming transducer is not compatible with the online recognizer: " +
            guard.error;
    return false;
  }
  encoderChunkFrames = guard.encoderChunkFrames;
  return true;
}

static bool applyOnlineModelPathsToConfig(
    const std::unordered_map<std::string, std::string>& paths,
    const std::string& modelType,
    sherpa_onnx::cxx::OnlineRecognizerConfig& config, std::string& error) {
  const SttQnnPaths qnn = qnnPathsOf(paths);
  if (!qnn.Empty()) {
    const OnlineSttModelKind kind = ParseOnlineSttModelType(modelType);
    if (!OnlineSttHasQnnPath(kind)) {
      error = "Streaming STT " + modelType + " has no QNN path (QNN streaming models are transducers)";
      return false;
    }
    // The ONNX slots stay empty: sherpa-onnx selects its QNN implementation by the context binaries.
    ApplyQnnModelConfig(kind, qnn, &config.model_config);
    return true;
  }
  if (modelType == "transducer") {
    config.model_config.transducer.encoder = paths.at("encoder");
    config.model_config.transducer.decoder = paths.at("decoder");
    config.model_config.transducer.joiner = paths.at("joiner");
    config.model_config.model_type = OnlineSttUpstreamModelType(modelType);
  } else if (modelType == "nemo_transducer") {
    config.model_config.transducer.encoder = paths.at("encoder");
    config.model_config.transducer.decoder = paths.at("decoder");
    config.model_config.transducer.joiner = paths.at("joiner");
    config.model_config.model_type = OnlineSttUpstreamModelType(modelType);
  } else if (modelType == "paraformer") {
    config.model_config.paraformer.encoder = paths.at("encoder");
    config.model_config.paraformer.decoder = paths.at("decoder");
    config.model_config.model_type = "paraformer";
  } else if (modelType == "zipformer2_ctc") {
    config.model_config.zipformer2_ctc.model = paths.at("model");
    config.model_config.model_type = "zipformer2";
  } else if (modelType == "nemo_ctc") {
    config.model_config.nemo_ctc.model = paths.at("model");
    config.model_config.model_type = "nemo_ctc";
  } else if (modelType == "tone_ctc") {
    config.model_config.t_one_ctc.model = paths.at("model");
    config.model_config.model_type = "t_one";
  } else {
    error = "Unsupported online STT model type: " + modelType;
    return false;
  }
  return true;
}

static OnlineSttInitResult createOnlineRecognizerFromPaths(
    const std::unordered_map<std::string, std::string>& paths,
    const std::string& modelType, bool enableEndpoint,
    const std::string& decodingMethod, int32_t maxActivePaths,
    const std::string& hotwordsFile, float hotwordsScore, int32_t numThreads,
    const std::string& provider, const std::string& ruleFsts,
    const std::string& ruleFars, float dither, float blankPenalty, bool debug,
    float rule1MinTrailingSilence, float rule2MinTrailingSilence,
    float rule3MinUtteranceLength, const std::string& modelingUnit,
    const std::string& bpeVocab,
    std::unique_ptr<sherpa_onnx::cxx::OnlineRecognizer>& recognizerOut,
    int32_t& sampleRateOut, int32_t& encoderChunkFramesOut) {
  OnlineSttInitResult result;
  sherpa_onnx::cxx::OnlineRecognizerConfig config;
  config.feat_config.sample_rate = 16000;
  config.feat_config.feature_dim = 80;
  (void)dither;
  config.decoding_method =
      decodingMethod.empty() ? "greedy_search" : decodingMethod;
  config.max_active_paths = maxActivePaths;
  config.enable_endpoint = enableEndpoint;
  config.rule1_min_trailing_silence =
      rule1MinTrailingSilence > 0 ? rule1MinTrailingSilence : 2.4f;
  config.rule2_min_trailing_silence =
      rule2MinTrailingSilence > 0 ? rule2MinTrailingSilence : 1.4f;
  config.rule3_min_utterance_length =
      rule3MinUtteranceLength > 0 ? rule3MinUtteranceLength : 20.f;
  config.hotwords_file = hotwordsFile;
  config.hotwords_score = hotwordsScore;
  config.rule_fsts = ruleFsts;
  config.rule_fars = ruleFars;
  config.blank_penalty = blankPenalty;
  config.model_config.num_threads = numThreads <= 0 ? 1 : numThreads;
  config.model_config.debug = debug;
  config.model_config.tokens =
      paths.count("tokens") ? paths.at("tokens") : "";

  const SttQnnPaths qnn = qnnPathsOf(paths);
  if (!qnn.Empty()) {
    const std::string files =
        CheckSttQnnFiles(OnlineSttQnnRoles(ParseOnlineSttModelType(modelType)), qnn);
    if (!files.empty()) {
      result.error = "STT_INVALID_ARGUMENT: " + files;
      LOGE("%s", result.error.c_str());
      return result;
    }
  }
  if (!applyOnlineModelPathsToConfig(paths, modelType, config, result.error)) {
    return result;
  }
  if (!applyHotwordsModelingUnit(paths, modelingUnit, bpeVocab,
                                 !hotwordsFile.empty(), config.model_config,
                                 result.error)) {
    LOGE("%s", result.error.c_str());
    return result;
  }
  // Upstream calls exit(-1) when the encoder metadata does not match the model
  // class it picks. Check the metadata first and return a coded error instead.
  int32_t encoderChunkFrames = 0;
  // A QNN set runs no ONNX guard: its files are context binaries. Its chunk size (info.txt,
  // milliseconds) gives the tail padding; without one the default 0.8 s is used.
  if (!qnn.Empty()) {
    const std::string chunkMs = mapValue(paths, "qnnChunkMs");
    if (!chunkMs.empty()) encoderChunkFrames = std::atoi(chunkMs.c_str()) / 10;
  } else if ((modelType == "transducer" || modelType == "nemo_transducer") &&
             !GuardOnlineTransducerPaths(paths, result.error, encoderChunkFrames)) {
    LOGE("%s", result.error.c_str());
    return result;
  }
  // The CTC families pass no guard: their chunk size is a metadata integer read from the model
  // file without ONNX Runtime (zipformer2 CTC: T, NeMo CTC: window_size). T-One has none.
  if (modelType == "zipformer2_ctc" || modelType == "nemo_ctc") {
    encoderChunkFrames = OnlineSttCtcEncoderChunkFrames(modelType, paths.at("model"));
  }

  const OnlineSttModelKind onlineKind = ParseOnlineSttModelType(modelType);
  const bool qnnSet = !qnn.Empty();
  const auto ladder = sherpa_onnx::RunProviderLadder(
      provider.empty() ? "cpu" : provider, "streaming stt",
      [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
        config.model_config.provider = step.engine_provider;
        const bool qnnAttempt = qnnSet && step.engine_provider == "qnn";
        if (qnnSet) {
          // Per attempt: the config object is reused across attempts.
          SetQnnHtpPerfMode(onlineKind,
                            qnnAttempt && sherpa_onnx::QnnEngineOptionsOf(step).htp_perf_mode,
                            &config.model_config);
        }
        if (qnnAttempt && !sherpa_onnx::PinQnnEngineLibraries(error)) {
          return false;
        }
        SHERPAONNX_STT_CAPTURE_ONLINE_CONFIG(config);
        SHERPAONNX_INJECT_OOM("stt", kInit);
        sherpa_onnx::cxx::OnlineRecognizer rec =
            sherpa_onnx::cxx::OnlineRecognizer::Create(config);
        if (rec.Get() == nullptr) {
          *error = sherpaonnx::NativeCreateNullMessage("OnlineRecognizer::Create");
          if (qnnAttempt && !sherpa_onnx::QnnRuntimePrepared()) {
            *error += " (prepareQnnRuntime was not called)";
          }
          return false;
        }
        recognizerOut =
            std::make_unique<sherpa_onnx::cxx::OnlineRecognizer>(std::move(rec));
        return true;
      },
      // sherpa-onnx's online recognizer builds only transducers with qnn; it exits otherwise.
      sherpa_onnx::EngineTraits(sherpa_onnx::EngineKind::kSherpa, OnlineSttHasQnnPath(onlineKind),
                                SttQnnModelFacts(OnlineSttQnnRoles(onlineKind), qnn)));
  result.providerReport = ladder.ReportJson();
  if (!ladder.ok) {
    if (ladder.out_of_memory) {
      // An allocation failure (std::bad_alloc, or one ONNX Runtime caught and
      // rethrew as text) ends the attempt list.
      result.errorCode = kSttErrorOutOfMemory;
      result.error = "Not enough memory to load the speech-to-text model: " + ladder.error;
    } else {
      result.error = "OnlineRecognizer Create failed: " + ladder.error;
    }
    LOGE("[SherpaOnnx:init] online-stt Create failed: %s", result.error.c_str());
    return result;
  }
  sampleRateOut = config.feat_config.sample_rate;
  encoderChunkFramesOut = encoderChunkFrames;
  result.success = true;
  result.executionProvider = ladder.execution_provider;
  LOGI("[SherpaOnnx:init] online-stt Create Get() ok");
  return result;
}

}  // namespace

std::string OnlineSttUpstreamModelType(const std::string& modelType) {
  // Transducers (icefall zipformer/zipformer2/conformer/lstm/ebranchformer and
  // NeMo) stay empty: upstream then reads `model_type` from the encoder
  // metadata. A hard-coded family here selects the wrong model class for the
  // other families and ends in upstream exit(-1).
  if (modelType == "transducer" || modelType == "nemo_transducer") return "";
  if (modelType == "paraformer") return "paraformer";
  if (modelType == "zipformer2_ctc") return "zipformer2";
  if (modelType == "nemo_ctc") return "nemo_ctc";
  if (modelType == "tone_ctc") return "t_one";
  return "";
}

struct OnlineSttWrapper::Impl {
  std::unique_ptr<sherpa_onnx::cxx::OnlineRecognizer> recognizer;
  std::unordered_map<std::string, sherpa_onnx::cxx::OnlineStream> streams;
  int32_t sampleRate = 16000;
  /** Encoder chunk size T (frames) from the encoder metadata; 0 when the family has none. */
  int32_t encoderChunkFrames = 0;
  bool initialized = false;
  /** The execution provider that runs (the attempt that created the engine). */
  std::string executionProvider = "cpu";
};

OnlineSttWrapper::OnlineSttWrapper() : pImpl(std::make_unique<Impl>()) {}

OnlineSttWrapper::~OnlineSttWrapper() { unload(); }

OnlineSttInitResult OnlineSttWrapper::initialize(
    const std::string& modelDir, const std::string& modelType,
    bool enableEndpoint, const std::string& decodingMethod,
    int32_t maxActivePaths, const std::string& hotwordsFile,
    float hotwordsScore, int32_t numThreads, const std::string& provider,
    const std::string& ruleFsts, const std::string& ruleFars, float dither,
    float blankPenalty, bool debug,
    // NOTE: rule*MustContainNonSilence, rule1/2MinUtteranceLength, and
    // rule3MinTrailingSilence are not exposed by the sherpa-onnx C++ CXX API
    // (cxx-api.h). Only rule1_min_trailing_silence, rule2_min_trailing_silence,
    // and rule3_min_utterance_length are supported.
    bool /* rule1MustContainNonSilence */, float rule1MinTrailingSilence,
    float /* rule1MinUtteranceLength */, bool /* rule2MustContainNonSilence */,
    float rule2MinTrailingSilence, float /* rule2MinUtteranceLength */,
    bool /* rule3MustContainNonSilence */, float /* rule3MinTrailingSilence */,
    float rule3MinUtteranceLength, const std::string& modelingUnit,
    const std::string& bpeVocab) {
  OnlineSttInitResult result;
  if (pImpl->initialized) {
    result.error = "Already initialized";
    return result;
  }
  if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
    result.error =
        "Model directory does not exist or is not a directory: " + modelDir;
    return result;
  }

  auto paths = scanOnlineModelPaths(modelDir, modelType);
  if (paths.empty()) {
    result.error =
        "Unsupported or invalid online STT model type or missing files: " +
        modelType;
    return result;
  }

  auto initResult = createOnlineRecognizerFromPaths(
      paths, modelType, enableEndpoint, decodingMethod, maxActivePaths,
      hotwordsFile, hotwordsScore, numThreads, provider, ruleFsts, ruleFars,
      dither, blankPenalty, debug, rule1MinTrailingSilence,
      rule2MinTrailingSilence, rule3MinUtteranceLength, modelingUnit, bpeVocab,
      pImpl->recognizer, pImpl->sampleRate, pImpl->encoderChunkFrames);
  if (initResult.success) {
    pImpl->initialized = true;
    pImpl->executionProvider = initResult.executionProvider;
  }
  return initResult;
}

OnlineSttInitResult OnlineSttWrapper::initializeCustom(
    const std::string& modelType, const OnlineSttModelPaths& paths,
    bool enableEndpoint, const std::string& decodingMethod,
    int32_t maxActivePaths, const std::string& hotwordsFile,
    float hotwordsScore, int32_t numThreads, const std::string& provider,
    const std::string& ruleFsts, const std::string& ruleFars, float dither,
    float blankPenalty, bool debug, bool /* rule1MustContainNonSilence */,
    float rule1MinTrailingSilence, float /* rule1MinUtteranceLength */,
    bool /* rule2MustContainNonSilence */, float rule2MinTrailingSilence,
    float /* rule2MinUtteranceLength */, bool /* rule3MustContainNonSilence */,
    float /* rule3MinTrailingSilence */, float rule3MinUtteranceLength,
    const std::string& modelingUnit, const std::string& bpeVocab) {
  OnlineSttInitResult result;
  if (pImpl->initialized) {
    result.error = "Already initialized";
    return result;
  }

  const OnlineSttModelKind kind = ParseOnlineSttModelType(modelType);
  if (kind == OnlineSttModelKind::kUnknown) {
    result.error = "Unsupported custom streaming STT model type: " + modelType;
    return result;
  }

  const auto validation = ValidateOnlineSttPaths(kind, paths, "custom");
  if (!validation.ok) {
    result.error = validation.error;
    return result;
  }

  auto initResult = createOnlineRecognizerFromPaths(
      onlinePathsToMap(paths), modelType, enableEndpoint, decodingMethod,
      maxActivePaths, hotwordsFile, hotwordsScore, numThreads, provider,
      ruleFsts, ruleFars, dither, blankPenalty, debug, rule1MinTrailingSilence,
      rule2MinTrailingSilence, rule3MinUtteranceLength, modelingUnit, bpeVocab,
      pImpl->recognizer, pImpl->sampleRate, pImpl->encoderChunkFrames);
  if (initResult.success) {
    pImpl->initialized = true;
    pImpl->executionProvider = initResult.executionProvider;
  }
  return initResult;
}

bool OnlineSttWrapper::createStream(const std::string& streamId,
                                    const std::string& hotwords,
                                    SttNativeFailure* failure) {
  if (!pImpl->initialized || !pImpl->recognizer) return false;
  if (pImpl->streams.count(streamId)) return false;
  return GuardSttNativeRun(failure, [&] {
    sherpa_onnx::cxx::OnlineStream stream =
        hotwords.empty() ? pImpl->recognizer->CreateStream()
                         : pImpl->recognizer->CreateStream(hotwords);
    pImpl->streams.emplace(streamId, std::move(stream));
  });
}

void OnlineSttWrapper::acceptWaveform(const std::string& streamId,
                                      int32_t sampleRate, const float* samples,
                                      size_t n) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end()) return;
  SHERPAONNX_INJECT_OOM("stt", kRun);
  it->second.AcceptWaveform(sampleRate, samples, static_cast<int32_t>(n));
}

void OnlineSttWrapper::inputFinished(const std::string& streamId) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end()) return;
  it->second.InputFinished();
}

void OnlineSttWrapper::decode(const std::string& streamId) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end() || !pImpl->recognizer) return;
  // Under a provider other than cpu a failure is STT_PROVIDER_FAILED.
  sherpa_onnx::RunEngine("STT", executionProvider(), [&] {
    SHERPAONNX_INJECT_OOM("stt", kRun);
    pImpl->recognizer->Decode(&it->second);
  });
}

bool OnlineSttWrapper::isReady(const std::string& streamId) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end() || !pImpl->recognizer) return false;
  return pImpl->recognizer->IsReady(&it->second);
}

OnlineSttStreamResult OnlineSttWrapper::getResult(
    const std::string& streamId) {
  OnlineSttStreamResult r;
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end() || !pImpl->recognizer) return r;
  sherpa_onnx::cxx::OnlineRecognizerResult res =
      pImpl->recognizer->GetResult(&it->second);
  r.text = res.text;
  r.tokens = res.tokens;
  r.timestampsUs.reserve(res.timestamps.size());
  for (float s : res.timestamps) {
    r.timestampsUs.push_back(static_cast<int64_t>(std::llround(static_cast<double>(s) * 1e6)));
  }
  // start_time exists only in the result JSON (see the parser). Models without
  // token times (e.g. streaming paraformer) never fill it, so 0 would be a wrong
  // value, not a position.
  double startSeconds = 0.0;
  if (!r.timestampsUs.empty() &&
      ParseOnlineResultStartTimeSeconds(res.json, &startSeconds) &&
      startSeconds >= 0.0) {
    r.startTimeUs = static_cast<int64_t>(std::llround(startSeconds * 1e6));
  }
  return r;
}

bool OnlineSttWrapper::isEndpoint(const std::string& streamId) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end() || !pImpl->recognizer) return false;
  return pImpl->recognizer->IsEndpoint(&it->second);
}

void OnlineSttWrapper::resetStream(const std::string& streamId) {
  auto it = pImpl->streams.find(streamId);
  if (it == pImpl->streams.end() || !pImpl->recognizer) return;
  pImpl->recognizer->Reset(&it->second);
}

void OnlineSttWrapper::releaseStream(const std::string& streamId) {
  pImpl->streams.erase(streamId);
}

void OnlineSttWrapper::unload() {
  pImpl->streams.clear();
  pImpl->recognizer.reset();
  pImpl->encoderChunkFrames = 0;
  pImpl->initialized = false;
}

const std::string& OnlineSttWrapper::executionProvider() const {
  return pImpl->executionProvider;
}

bool OnlineSttWrapper::isInitialized() const {
  return pImpl->initialized && pImpl->recognizer != nullptr;
}

int32_t OnlineSttWrapper::getSampleRate() const { return pImpl->sampleRate; }

int32_t OnlineSttWrapper::encoderChunkFrames() const { return pImpl->encoderChunkFrames; }

size_t OnlineSttWrapper::tailPadSamples() const {
  return OnlineSttTailPadSamples(pImpl->sampleRate, pImpl->encoderChunkFrames);
}

}  // namespace sherpaonnx
