#pragma once

/**
 * The one builder of the offline recognizer config (sherpa-onnx cxx::OfflineRecognizerConfig),
 * shared by SttWrapper::initialize (auto-detected paths) and SttWrapper::initializeCustom
 * (explicit paths): both end in the same SttModelPaths, so both build the same config.
 */

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx/c-api/cxx-api.h"

namespace sherpaonnx {

/** Everything of an init call that goes into the config, besides the model paths. */
struct SttOfflineConfigOptions {
    std::optional<std::string> hotwordsFile;
    std::optional<float> hotwordsScore;
    std::optional<int32_t> numThreads;
    std::optional<std::string> ruleFsts;
    std::optional<std::string> ruleFars;
    const SttWhisperOptions* whisper = nullptr;
    const SttSenseVoiceOptions* senseVoice = nullptr;
    const SttCanaryOptions* canary = nullptr;
    const SttFunAsrNanoOptions* funasrNano = nullptr;
    const SttQwen3AsrOptions* qwen3Asr = nullptr;
    const SttCohereTranscribeOptions* cohereTranscribe = nullptr;
    std::optional<std::string> modelingUnit;
    std::optional<std::string> bpeVocab;
    /** The paths come from auto-detection (SttWrapper::initialize): Cohere Transcribe defaults to English. */
    bool autoDetected = false;
};

/** True for the model kinds the offline recognizer builds (FillOfflineModelConfig knows them). */
bool OfflineConfigSupportsKind(SttModelKind kind);

/**
 * Fills `config` for `kind` from `paths` and `opts`, in this order: the family's model paths,
 * tokens and BPE vocabulary, how hotwords are tokenized, the family's options, the hotwords file
 * check, then decoding, threads, hotwords and rule files. The provider is not set (the attempt
 * list sets it per attempt). Returns the coded error (`STT_MODELING_UNIT_INVALID`,
 * `STT_BPE_VOCAB_REQUIRED`, `STT_HOTWORDS_UNSUPPORTED`, `STT_HOTWORDS_FILE_INVALID`) or nullopt.
 * A kind without an offline config (OfflineConfigSupportsKind false) is an error too; callers
 * check it first to word their own message.
 */
std::optional<std::string> FillOfflineModelConfig(SttModelKind kind, const SttModelPaths& paths,
                                                  const SttOfflineConfigOptions& opts,
                                                  sherpa_onnx::cxx::OfflineRecognizerConfig* config);

#ifdef SHERPAONNX_STT_CONFIG_CAPTURE_HOST_TEST
/** Host tests only: sees the config each attempt hands to OfflineRecognizer::Create. */
inline std::function<void(const sherpa_onnx::cxx::OfflineRecognizerConfig&)>& SttOfflineConfigCaptureForTesting() {
    static std::function<void(const sherpa_onnx::cxx::OfflineRecognizerConfig&)> fn;
    return fn;
}
#define SHERPAONNX_STT_CAPTURE_CONFIG(c) \
    do { \
        if (::sherpaonnx::SttOfflineConfigCaptureForTesting()) ::sherpaonnx::SttOfflineConfigCaptureForTesting()(c); \
    } while (0)
#else
#define SHERPAONNX_STT_CAPTURE_CONFIG(c) ((void)0)
#endif

/** Hotwords are supported for transducer and NeMo transducer (sherpa-onnx; NeMo: #3077). */
bool SttKindSupportsHotwords(SttModelKind kind);

/** The error message when the hotwords file is invalid, else nullopt. */
std::optional<std::string> ValidateSttHotwordsFile(const std::string& filePath);

}  // namespace sherpaonnx
