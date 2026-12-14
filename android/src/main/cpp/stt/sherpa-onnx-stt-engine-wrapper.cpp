/**
 * sherpa-onnx-stt-engine-wrapper.cpp
 *
 * Purpose: Wraps the sherpa-onnx C++ OfflineRecognizer . Builds config from SttModelPaths,
 * creates/destroys recognizer and streams, runs recognition and returns results. Used by SherpaOnnx+STT.mm.
 */

#include "sherpa-onnx-stt-engine-wrapper.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "../ort/OomInjection.h"
#include "sherpa-onnx-stt-modeling-unit.h"
#include "sherpa-onnx-stt-offline-config.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-stt.h"
#include "sherpa-onnx-stt-online-guard.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-qnn-pack-info.h"
#include "sherpa-onnx-stt-qnn-config.h"
#include "ort/QnnRuntime.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include <cstdio>
#ifdef __ANDROID__
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:stt", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:stt", __VA_ARGS__)
#elif defined(__APPLE__)
#define LOGI(...) do { std::fprintf(stderr, "[SherpaOnnx:stt] "); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#define LOGE(...) LOGI(__VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

// Use C++17 filesystem (podspec enforces C++17)
#include <filesystem>
namespace fs = std::filesystem;

// sherpa-onnx headers - use C++ API (RAII wrapper around C API)
#include "sherpa-onnx/c-api/cxx-api.h"

namespace sherpaonnx {

namespace {

bool HasLiveRecognizerHandle(
    const std::optional<sherpa_onnx::cxx::OfflineRecognizer>& recognizer
) {
    return recognizer.has_value() && recognizer->Get() != nullptr;
}

/** Qwen3-ASR reads hotwords from the stream option "hotwords" (comma-separated), not from hotwords_file. */
static std::string NormalizeQwen3HotwordsCsv(const std::string& s) {
    if (s.empty()) return "";
    std::string flat;
    flat.reserve(s.size());
    for (unsigned char uc : s) {
        char c = static_cast<char>(uc);
        if (c == '\n' || c == '\r') flat += ',';
        else flat += c;
    }
    std::vector<std::string> parts;
    std::istringstream iss(flat);
    std::string part;
    while (std::getline(iss, part, ',')) {
        size_t a = part.find_first_not_of(" \t");
        if (a == std::string::npos) continue;
        size_t b = part.find_last_not_of(" \t");
        parts.push_back(part.substr(a, b - a + 1));
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += ',';
        out += parts[i];
    }
    return out;
}

}  // namespace

class SttWrapper::Impl {
public:
    bool initialized = false;
    std::string modelDir;
    sherpaonnx::SttModelKind currentModelKind = sherpaonnx::SttModelKind::kUnknown;
    std::optional<sherpa_onnx::cxx::OfflineRecognizer> recognizer;
    std::optional<sherpa_onnx::cxx::OfflineRecognizerConfig> lastConfig;
    std::string qwen3_hotwords_csv;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
};

SttWrapper::SttWrapper() : pImpl(std::make_unique<Impl>()) {
    LOGI("SttWrapper created");
}

namespace {

// Upstream calls exit(-1) when a streaming transducer reaches the offline
// recognizer. Check the encoder first and return a coded error instead.
bool GuardOfflineTransducer(SttModelKind kind, const SttModelPaths& paths, std::string& error) {
    if (kind != SttModelKind::kTransducer && kind != SttModelKind::kNemoTransducer) {
        return true;
    }
    // QNN context binaries are no ONNX models: their pack's info.txt says whether they are a
    // streaming model (a chunk size), the same fact detection reads.
    if (!paths.qnn.Empty()) {
        if (model_detect::ReadQnnInfoTxtNextTo(paths.qnn.encoder).streaming) {
            error =
                "STT_MODEL_NOT_OFFLINE: this is a streaming transducer (the info.txt of its QNN "
                "context binaries states a chunk size); it cannot run in the offline recognizer. "
                "Use createStreamingStt.";
            return false;
        }
        return true;
    }
    const auto guard =
        sherpaonnx::stt::online_guard::GuardTransducerOfflineCompatibility(paths, "");
    if (!guard.passed) {
        error = guard.error;
        return false;
    }
    return true;
}

}  // namespace

SttWrapper::~SttWrapper() {
    release();
    LOGI("SttWrapper destroyed");
}


namespace {

/**
 * Runs the attempt list on `config` and keeps the recognizer the first created attempt built.
 * Sets the result's report, error, error code and provider; returns whether one was created.
 */
bool CreateOfflineRecognizer(sherpa_onnx::cxx::OfflineRecognizerConfig& config, SttModelKind kind,
                             const SttQnnPaths& qnn, const std::optional<std::string>& provider,
                             std::optional<sherpa_onnx::cxx::OfflineRecognizer>& recognizerOut,
                             SttInitializeResult& result, const char* logWhat) {
    const std::string requestedProvider = provider.value_or("cpu");
    const bool qnnSet = !qnn.Empty();
    try {
        const auto ladder = sherpa_onnx::RunProviderLadder(
            requestedProvider, "stt",
            [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                config.model_config.provider = step.engine_provider;
                const bool qnnAttempt = qnnSet && step.engine_provider == "qnn";
                if (qnnSet) {
                    // Per attempt: the config object is reused across attempts.
                    SetQnnHtpPerfMode(kind, qnnAttempt && sherpa_onnx::QnnEngineOptionsOf(step).htp_perf_mode,
                                      &config.model_config);
                }
                if (qnnAttempt && !sherpa_onnx::PinQnnEngineLibraries(error)) {
                    return false;
                }
                SHERPAONNX_STT_CAPTURE_CONFIG(config);
                SHERPAONNX_INJECT_OOM("stt", kInit);
                auto created = sherpa_onnx::cxx::OfflineRecognizer::Create(config);
                if (created.Get() == nullptr) {
                    *error = sherpaonnx::NativeCreateNullMessage("OfflineRecognizer::Create");
                    if (qnnAttempt && !sherpa_onnx::QnnRuntimePrepared()) {
                        *error += " (prepareQnnRuntime has not succeeded in this process)";
                    }
                    return false;
                }
                recognizerOut = std::move(created);
                return true;
            },
            sherpa_onnx::EngineTraits(sherpa_onnx::EngineKind::kSherpa, SttHasQnnPath(kind),
                                      SttQnnModelFacts(SttQnnRoles(kind), qnn)));
        result.providerReport = ladder.ReportJson();
        if (!ladder.ok) {
            // Out of memory ends the attempt list and keeps its code.
            result.error = ladder.out_of_memory
                ? std::string("Not enough memory to load the speech-to-text model: ") + ladder.error
                : ladder.error;
            if (ladder.out_of_memory) result.errorCode = kSttErrorOutOfMemory;
            result.success = false;
            LOGE("[SherpaOnnx:init] %s Create Get()==null branch=reject", logWhat);
            return false;
        }
        result.executionProvider = ladder.execution_provider;
        LOGI("[SherpaOnnx:init] %s Create Get() ok", logWhat);
        return true;
    } catch (const std::bad_alloc& e) {
        LOGE("Out of memory creating recognizer: %s", e.what());
        result.success = false;
        result.error = std::string("Not enough memory to load the speech-to-text model: ") + e.what();
        result.errorCode = kSttErrorOutOfMemory;
        return false;
    }
}

SttOfflineConfigOptions MakeConfigOptions(
    const std::optional<std::string>& hotwordsFile, const std::optional<float>& hotwordsScore,
    const std::optional<int32_t>& numThreads, const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars, const SttWhisperOptions* whisperOpts,
    const SttSenseVoiceOptions* senseVoiceOpts, const SttCanaryOptions* canaryOpts,
    const SttFunAsrNanoOptions* funasrNanoOpts, const SttQwen3AsrOptions* qwen3AsrOpts,
    const SttCohereTranscribeOptions* cohereTranscribeOpts,
    const std::optional<std::string>& modelingUnit, const std::optional<std::string>& bpeVocab) {
    SttOfflineConfigOptions o;
    o.hotwordsFile = hotwordsFile;
    o.hotwordsScore = hotwordsScore;
    o.numThreads = numThreads;
    o.ruleFsts = ruleFsts;
    o.ruleFars = ruleFars;
    o.whisper = whisperOpts;
    o.senseVoice = senseVoiceOpts;
    o.canary = canaryOpts;
    o.funasrNano = funasrNanoOpts;
    o.qwen3Asr = qwen3AsrOpts;
    o.cohereTranscribe = cohereTranscribeOpts;
    o.modelingUnit = modelingUnit;
    o.bpeVocab = bpeVocab;
    return o;
}

}  // namespace

SttInitializeResult SttWrapper::createFromPaths(SttModelKind kind, const SttModelPaths& paths,
                                                const SttOfflineConfigOptions& opts,
                                                const std::optional<std::string>& provider,
                                                const char* logWhat) {
    SttInitializeResult result;
    result.success = false;

    if (!paths.qnn.Empty()) {
        // Before anything is created: every context binary is an existing file.
        const std::string files = CheckSttQnnFiles(SttQnnRoles(kind), paths.qnn);
        if (!files.empty()) {
            result.error = files;
            result.errorCode = kSttErrorInvalidArgument;
            LOGE("%s", result.error.c_str());
            return result;
        }
    }

    if (!GuardOfflineTransducer(kind, paths, result.error)) {
        LOGE("%s", result.error.c_str());
        return result;
    }

    sherpa_onnx::cxx::OfflineRecognizerConfig config;
    config.feat_config.sample_rate = 16000;
    config.feat_config.feature_dim = 80;
    if (auto err = FillOfflineModelConfig(kind, paths, opts, &config)) {
        result.error = *err;
        LOGE("%s", result.error.c_str());
        return result;
    }
    // QNN context binaries: the family's qnn_config; the ONNX slots stay empty.
    ApplyQnnModelConfig(kind, paths.qnn, &config.model_config);

    pImpl->qwen3_hotwords_csv.clear();
    if (kind == SttModelKind::kQwen3Asr && opts.qwen3Asr &&
        opts.qwen3Asr->hotwords.has_value() && !opts.qwen3Asr->hotwords->empty()) {
        pImpl->qwen3_hotwords_csv = NormalizeQwen3HotwordsCsv(*opts.qwen3Asr->hotwords);
    }

    if (kind == SttModelKind::kWhisper && !config.model_config.whisper.encoder.empty() &&
        !config.model_config.whisper.decoder.empty()) {
        LOGI("Initializing Whisper model with encoder: %s, decoder: %s",
             config.model_config.whisper.encoder.c_str(), config.model_config.whisper.decoder.c_str());
    } else if (kind == SttModelKind::kQwen3Asr) {
        LOGI("Initializing Qwen3 ASR: conv=%s encoder=%s decoder=%s tokenizer=%s",
             config.model_config.qwen3_asr.conv_frontend.c_str(),
             config.model_config.qwen3_asr.encoder.c_str(),
             config.model_config.qwen3_asr.decoder.c_str(),
             config.model_config.qwen3_asr.tokenizer.c_str());
    } else if (kind == SttModelKind::kCohereTranscribe) {
        LOGI("Initializing Cohere Transcribe: encoder=%s decoder=%s language=%s",
             config.model_config.cohere_transcribe.encoder.c_str(),
             config.model_config.cohere_transcribe.decoder.c_str(),
             config.model_config.cohere_transcribe.language.c_str());
    }

    if (!CreateOfflineRecognizer(config, kind, paths.qnn, provider, pImpl->recognizer, result, logWhat)) {
        return result;
    }
    pImpl->executionProvider = result.executionProvider;
    pImpl->lastConfig = config;
    pImpl->currentModelKind = kind;
    pImpl->initialized = true;
    result.success = true;
    result.decodingMethod = config.decoding_method;
    return result;
}

SttInitializeResult SttWrapper::initialize(
    const std::string& modelDir,
    const std::string& quantization,
    const std::optional<std::string>& modelType,
    bool debug,
    const std::optional<std::string>& hotwordsFile,
    const std::optional<float>& hotwordsScore,
    const std::optional<int32_t>& numThreads,
    const std::optional<std::string>& provider,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<float>& dither,
    const SttWhisperOptions* whisperOpts,
    const SttSenseVoiceOptions* senseVoiceOpts,
    const SttCanaryOptions* canaryOpts,
    const SttFunAsrNanoOptions* funasrNanoOpts,
    const SttQwen3AsrOptions* qwen3AsrOpts,
    const SttCohereTranscribeOptions* cohereTranscribeOpts,
    const std::optional<std::string>& modelingUnit,
    const std::optional<std::string>& bpeVocab
) {
    SttInitializeResult result;
    result.success = false;
    (void)dither;  // FeatureConfig in bundled cxx-api.h has no dither; reserve for future use

    if (pImpl->initialized) {
        release();
    }

    if (modelDir.empty()) {
        result.error = "Model directory is empty";
        LOGE("%s", result.error.c_str());
        return result;
    }

    try {
        const std::string detectModelType =
            (modelType.has_value() && !modelType->empty()) ? *modelType : "auto";
        auto detect = DetectSttModel(
            std::optional<std::string>(modelDir),
            std::nullopt,
            detectModelType,
            quantization,
            debug);
        if (!detect.ok) {
            result.error = detect.error;
            LOGE("%s", result.error.c_str());
            return result;
        }
        if (!OfflineConfigSupportsKind(detect.selectedKind)) {
            result.error = "No compatible model type detected in " + modelDir;
            LOGE("%s", result.error.c_str());
            return result;
        }

        const SttOfflineConfigOptions opts = MakeConfigOptions(
            hotwordsFile, hotwordsScore, numThreads, ruleFsts, ruleFars, whisperOpts, senseVoiceOpts,
            canaryOpts, funasrNanoOpts, qwen3AsrOpts, cohereTranscribeOpts, modelingUnit, bpeVocab);
        result = createFromPaths(detect.selectedKind, detect.paths, opts, provider, "stt");
        if (!result.success) return result;

        pImpl->modelDir = modelDir;
        result.detectedModels = detect.detectedModels;
        result.modelType = detect.detectedModels.empty() ? "" : detect.detectedModels[0].type;
        return result;
    } catch (const std::exception& e) {
        result.error = std::string("Exception during initialization: ") + e.what();
        LOGE("%s", result.error.c_str());
        return result;
    } catch (...) {
        result.error = "Unknown exception during initialization";
        LOGE("%s", result.error.c_str());
        return result;
    }
}

const std::string& SttWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

SttInitializeResult SttWrapper::initializeCustom(
    const std::string& modelType,
    const SttModelPaths& paths,
    bool debug,
    const std::optional<std::string>& hotwordsFile,
    const std::optional<float>& hotwordsScore,
    const std::optional<int32_t>& numThreads,
    const std::optional<std::string>& provider,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<float>& dither,
    const SttWhisperOptions* whisperOpts,
    const SttSenseVoiceOptions* senseVoiceOpts,
    const SttCanaryOptions* canaryOpts,
    const SttFunAsrNanoOptions* funasrNanoOpts,
    const SttQwen3AsrOptions* qwen3AsrOpts,
    const SttCohereTranscribeOptions* cohereTranscribeOpts,
    const std::optional<std::string>& modelingUnit,
    const std::optional<std::string>& bpeVocab
) {
    SttInitializeResult result;
    result.success = false;
    (void)debug;
    (void)dither;

    if (pImpl->initialized) {
        release();
    }

    const SttModelKind selectedKind = ParseSttModelType(modelType);
    if (selectedKind == SttModelKind::kUnknown) {
        result.error = "Unsupported custom STT model type: " + modelType;
        LOGE("%s", result.error.c_str());
        return result;
    }

    auto validation = ValidateSttPaths(selectedKind, paths, "custom");
    if (!validation.ok) {
        result.error = validation.error;
        LOGE("%s", result.error.c_str());
        return result;
    }

    try {
        if (!OfflineConfigSupportsKind(selectedKind)) {
            result.error = "Unsupported custom STT model kind";
            return result;
        }
        const SttOfflineConfigOptions opts = MakeConfigOptions(
            hotwordsFile, hotwordsScore, numThreads, ruleFsts, ruleFars, whisperOpts, senseVoiceOpts,
            canaryOpts, funasrNanoOpts, qwen3AsrOpts, cohereTranscribeOpts, modelingUnit, bpeVocab);
        result = createFromPaths(selectedKind, paths, opts, provider, "stt custom");
        if (!result.success) return result;

        pImpl->modelDir = "custom";
        result.detectedModels.push_back({modelType, "custom"});
        result.modelType = modelType;
        return result;
    } catch (const std::exception& e) {
        result.error = std::string("Exception during custom initialization: ") + e.what();
        return result;
    }
}

namespace {
/** sherpa-onnx token times are float seconds; the SDK carries whole µs from here on. */
std::vector<int64_t> secondsToUs(const std::vector<float>& seconds) {
    std::vector<int64_t> out;
    out.reserve(seconds.size());
    for (float s : seconds) out.push_back(static_cast<int64_t>(std::llround(static_cast<double>(s) * 1e6)));
    return out;
}

SttRecognitionResult offlineResultToSttResult(const sherpa_onnx::cxx::OfflineRecognizerResult& r) {
    SttRecognitionResult out;
    out.text = r.text;
    out.tokens = r.tokens;
    out.timestampsUs = secondsToUs(r.timestamps);
    out.lang = r.lang;
    out.emotion = r.emotion;
    out.event = r.event;
    out.durationsUs = secondsToUs(r.durations);
    return out;
}
}  // namespace

SttRecognitionResult SttWrapper::transcribeFile(const std::string& filePath) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }

    auto fileExists = [](const std::string& path) -> bool {
        std::error_code ec;
        return fs::exists(path, ec) && !ec;
    };

    LOGI("Transcribe: file=%s", filePath.c_str());
    if (!fileExists(filePath)) {
        LOGE("Audio file not found: %s", filePath.c_str());
        throw std::runtime_error(std::string("Audio file not found: ") + filePath);
    }

    sherpa_onnx::cxx::Wave wave;
    try {
        wave = sherpa_onnx::cxx::ReadWave(filePath);
    } catch (const std::exception& e) {
        LOGE("Transcribe: ReadWave failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("Transcribe: ReadWave failed (unknown exception)");
        throw std::runtime_error(std::string("Failed to read audio file: ") + filePath);
    }

    if (wave.samples.empty()) {
        LOGE("Audio file is empty or failed to read: %s", filePath.c_str());
        throw std::runtime_error(std::string("Audio file is empty or could not be read: ") + filePath);
    }

    // Ensure safe conversions: AcceptWaveform expects 32-bit ints
    if (wave.samples.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        LOGE("Audio too large: sample count %zu exceeds int32_t max", wave.samples.size());
        throw std::runtime_error("Audio too large to process");
    }

    if (wave.sample_rate <= 0) {
        LOGE("Sample rate invalid: %d", wave.sample_rate);
        throw std::runtime_error("Unsupported sample rate");
    }
    const int32_t sample_rate = wave.sample_rate;

    int32_t n_samples = static_cast<int32_t>(wave.samples.size());

    try {
        // The engine run: under a provider other than cpu a failure is STT_PROVIDER_FAILED.
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            stream.AcceptWaveform(sample_rate, wave.samples.data(), n_samples);
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("Transcribe: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("Transcribe: recognition failed (unknown exception)");
        throw std::runtime_error(
            "Recognition failed. Ensure the model supports offline decoding and audio is 16 kHz mono WAV."
        );
    }
}

SttRecognitionResult SttWrapper::transcribeSamples(const float* samples, int32_t numSamples,
                                                     int32_t sampleRate) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    if (samples == nullptr || numSamples <= 0) {
        SttRecognitionResult empty;
        return empty;
    }
    try {
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            stream.AcceptWaveform(sampleRate, samples, numSamples);
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("TranscribeSamples: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("TranscribeSamples: recognition failed (unknown exception)");
        throw std::runtime_error("Recognition failed.");
    }
}

SttRecognitionResult SttWrapper::transcribeSamples(const std::vector<float>& samples, int32_t sampleRate) {
    if (samples.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        LOGE("Samples too large: %zu", samples.size());
        throw std::runtime_error("Samples array too large to process");
    }
    return transcribeSamples(samples.empty() ? nullptr : samples.data(),
                             static_cast<int32_t>(samples.size()), sampleRate);
}

SttRecognitionResult SttWrapper::transcribeSamplesChunked(const std::vector<float>& samples, int32_t sampleRate, int32_t chunkSize) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    if (samples.empty()) {
        SttRecognitionResult empty;
        return empty;
    }
    const int32_t n = static_cast<int32_t>(samples.size());
    const int32_t cs = std::max(1, chunkSize);
    try {
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            if (n <= cs) {
                stream.AcceptWaveform(sampleRate, samples.data(), n);
            } else {
                // Long segment: feed in chunkSize batches. Whisper uses a 30-second internal window.
                int32_t offset = 0;
                while (offset < n) {
                    int32_t count = std::min(cs, n - offset);
                    stream.AcceptWaveform(sampleRate, samples.data() + offset, count);
                    offset += count;
                }
            }
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("TranscribeSamplesChunked: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("TranscribeSamplesChunked: recognition failed (unknown exception)");
        throw std::runtime_error("Recognition failed.");
    }
}

void SttWrapper::setConfig(const SttRuntimeConfigOptions& options) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer) || !pImpl->lastConfig.has_value()) {
        LOGE("Not initialized or no stored config.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    auto& config = pImpl->lastConfig.value();
    if (options.hotwords_file.has_value() && !options.hotwords_file->empty()) {
        if (!SttKindSupportsHotwords(pImpl->currentModelKind)) {
            LOGE("Hotwords are only supported for transducer models.");
            throw std::runtime_error("STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models (transducer, nemo_transducer). Current model type is not transducer.");
        }
        auto validateErr = ValidateSttHotwordsFile(*options.hotwords_file);
        if (validateErr.has_value()) {
            LOGE("%s", validateErr->c_str());
            throw std::runtime_error("STT_HOTWORDS_FILE_INVALID: " + *validateErr);
        }
    }
    if (options.decoding_method.has_value()) config.decoding_method = *options.decoding_method;
    if (options.max_active_paths.has_value()) config.max_active_paths = *options.max_active_paths;
    if (options.hotwords_file.has_value()) config.hotwords_file = *options.hotwords_file;
    if (options.hotwords_score.has_value()) config.hotwords_score = *options.hotwords_score;
    if (options.blank_penalty.has_value()) config.blank_penalty = *options.blank_penalty;
    if (options.rule_fsts.has_value()) config.rule_fsts = *options.rule_fsts;
    if (options.rule_fars.has_value()) config.rule_fars = *options.rule_fars;
    if (!config.hotwords_file.empty()) {
        config.decoding_method = "modified_beam_search";
        config.max_active_paths = std::max(4, config.max_active_paths);
    }
    pImpl->recognizer.value().SetConfig(config);
}

bool SttWrapper::isInitialized() const {
    return pImpl->initialized;
}

void SttWrapper::release() {
    if (pImpl->initialized) {
        pImpl->recognizer.reset();
        pImpl->lastConfig.reset();
        pImpl->qwen3_hotwords_csv.clear();
        pImpl->initialized = false;
        pImpl->modelDir.clear();
        pImpl->currentModelKind = sherpaonnx::SttModelKind::kUnknown;
    }
}

} // namespace sherpaonnx
