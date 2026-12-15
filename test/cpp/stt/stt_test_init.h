// Test helpers of the offline STT wrapper tests: the call shape they had before the shared init
// (ResolveSttInit, tested in stt_init_resolve_test.cpp), turned into the resolved SttEngineConfig
// the wrapper loads. A custom init validates its paths here the way ResolveSttInit does; an auto
// init takes the (stubbed) detection result.
#pragma once

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-init.h"
#include "sherpa-onnx-stt-text-options.h"
#include "sherpa-onnx-validate-stt.h"

#include <optional>
#include <string>

namespace stt_test {

using TextOpt = std::optional<std::string>;

inline void ApplyRows(sherpaonnx::SttEngineConfig& c, bool debug, const TextOpt& hotwordsFile,
                      const std::optional<float>& hotwordsScore, const std::optional<int32_t>& numThreads,
                      const TextOpt& provider, const TextOpt& ruleFsts, const TextOpt& ruleFars,
                      const sherpaonnx::SttWhisperOptions* whisper,
                      const sherpaonnx::SttSenseVoiceOptions* senseVoice,
                      const sherpaonnx::SttCanaryOptions* canary,
                      const sherpaonnx::SttFunAsrNanoOptions* funasrNano,
                      const sherpaonnx::SttQwen3AsrOptions* qwen3Asr,
                      const sherpaonnx::SttCohereTranscribeOptions* cohere, const TextOpt& modelingUnit,
                      const TextOpt& bpeVocab) {
  c.debug = debug;
  c.hotwordsFile = hotwordsFile.value_or("");
  c.hotwordsScore = hotwordsScore.value_or(sherpaonnx::SttInitDefaults::kHotwordsScore);
  c.numThreads = numThreads.value_or(sherpaonnx::SttInitDefaults::kNumThreads);
  c.provider = provider.value_or(sherpaonnx::SttInitDefaults::kProvider);
  c.ruleFsts = ruleFsts.value_or("");
  c.ruleFars = ruleFars.value_or("");
  c.modelingUnit = modelingUnit.value_or("");
  c.bpeVocab = bpeVocab.value_or("");
  if (whisper) c.modelOptions.whisper = *whisper;
  if (senseVoice) c.modelOptions.senseVoice = *senseVoice;
  if (canary) c.modelOptions.canary = *canary;
  if (funasrNano) c.modelOptions.funasrNano = *funasrNano;
  if (qwen3Asr) c.modelOptions.qwen3Asr = *qwen3Asr;
  if (cohere) c.modelOptions.cohereTranscribe = *cohere;
}

/** The text option checks ResolveSttInit runs before the load, then the load. */
inline sherpaonnx::SttInitializeResult Load(sherpaonnx::SttWrapper& stt, const sherpaonnx::SttEngineConfig& c) {
  if (const auto error = sherpaonnx::CheckSttTextOptions(c.kind, c.paths, c.hotwordsFile, c.modelingUnit, c.bpeVocab)) {
    sherpaonnx::SttInitializeResult failed;
    failed.success = false;
    failed.error = error->message;
    return failed;
  }
  return stt.initialize(c);
}

/** A custom init: the type and the paths are checked as ResolveSttInit does, then the engine loads. */
inline sherpaonnx::SttInitializeResult InitCustom(
    sherpaonnx::SttWrapper& stt, const std::string& modelType, const sherpaonnx::SttModelPaths& paths,
    bool debug = false, const TextOpt& hotwordsFile = std::nullopt,
    const std::optional<float>& hotwordsScore = std::nullopt, const std::optional<int32_t>& numThreads = std::nullopt,
    const TextOpt& provider = std::nullopt, const TextOpt& ruleFsts = std::nullopt,
    const TextOpt& ruleFars = std::nullopt, const std::optional<float>& dither = std::nullopt,
    const sherpaonnx::SttWhisperOptions* whisper = nullptr,
    const sherpaonnx::SttSenseVoiceOptions* senseVoice = nullptr, const sherpaonnx::SttCanaryOptions* canary = nullptr,
    const sherpaonnx::SttFunAsrNanoOptions* funasrNano = nullptr,
    const sherpaonnx::SttQwen3AsrOptions* qwen3Asr = nullptr,
    const sherpaonnx::SttCohereTranscribeOptions* cohere = nullptr, const TextOpt& modelingUnit = std::nullopt,
    const TextOpt& bpeVocab = std::nullopt) {
  sherpaonnx::SttInitializeResult failed;
  failed.success = false;
  const sherpaonnx::SttModelKind kind = sherpaonnx::ParseSttModelType(modelType);
  if (kind == sherpaonnx::SttModelKind::kUnknown) {
    failed.error = "Unsupported custom STT model type: " + modelType;
    return failed;
  }
  const auto validation = sherpaonnx::ValidateSttPaths(kind, paths, "modelPaths");
  if (!validation.ok) {
    failed.error = validation.error;
    return failed;
  }
  sherpaonnx::SttEngineConfig c;
  c.custom = true;
  c.kind = kind;
  c.modelType = modelType;
  c.paths = paths;
  c.detectedModels.push_back({modelType, "custom"});
  if (dither.has_value()) c.dither = *dither;
  ApplyRows(c, debug, hotwordsFile, hotwordsScore, numThreads, provider, ruleFsts, ruleFars, whisper, senseVoice,
            canary, funasrNano, qwen3Asr, cohere, modelingUnit, bpeVocab);
  return Load(stt, c);
}

/** An auto init: the (stubbed) detection result of the host test, as ResolveSttInit takes it. */
inline sherpaonnx::SttInitializeResult InitAuto(
    sherpaonnx::SttWrapper& stt, const std::string& modelDir, const std::string& quantization = "",
    const TextOpt& modelType = std::nullopt, bool debug = false, const TextOpt& hotwordsFile = std::nullopt,
    const std::optional<float>& hotwordsScore = std::nullopt, const std::optional<int32_t>& numThreads = std::nullopt,
    const TextOpt& provider = std::nullopt, const TextOpt& ruleFsts = std::nullopt,
    const TextOpt& ruleFars = std::nullopt, const std::optional<float>& dither = std::nullopt,
    const sherpaonnx::SttWhisperOptions* whisper = nullptr,
    const sherpaonnx::SttSenseVoiceOptions* senseVoice = nullptr, const sherpaonnx::SttCanaryOptions* canary = nullptr,
    const sherpaonnx::SttFunAsrNanoOptions* funasrNano = nullptr,
    const sherpaonnx::SttQwen3AsrOptions* qwen3Asr = nullptr,
    const sherpaonnx::SttCohereTranscribeOptions* cohere = nullptr, const TextOpt& modelingUnit = std::nullopt,
    const TextOpt& bpeVocab = std::nullopt) {
  sherpaonnx::SttInitializeResult failed;
  failed.success = false;
  const sherpaonnx::SttDetectResult detect = sherpaonnx::DetectSttModel(
      std::optional<std::string>(modelDir), std::nullopt, modelType.value_or("auto"), quantization, debug);
  if (!detect.ok || detect.selectedKind == sherpaonnx::SttModelKind::kUnknown) {
    failed.error = detect.error;
    return failed;
  }
  sherpaonnx::SttEngineConfig c;
  c.kind = detect.selectedKind;
  c.paths = detect.paths;
  c.modelDir = modelDir;
  c.detectedModels = detect.detectedModels;
  c.modelType = detect.detectedModels.empty() ? "" : detect.detectedModels[0].type;
  if (dither.has_value()) c.dither = *dither;
  ApplyRows(c, debug, hotwordsFile, hotwordsScore, numThreads, provider, ruleFsts, ruleFars, whisper, senseVoice,
            canary, funasrNano, qwen3Asr, cohere, modelingUnit, bpeVocab);
  return Load(stt, c);
}

}  // namespace stt_test
