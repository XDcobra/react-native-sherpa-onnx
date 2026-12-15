/**
 * sherpa-onnx-tts-engine-wrapper.cpp
 *
 * Shared CXX OfflineTts wrapper for TTS (Android + iOS). Builds config from
 * TtsModelPaths, creates TTS instance, generates audio from text.
 */

#include "sherpa-onnx-tts-engine-wrapper.h"
#include "../common/SoReleaseNoThrow.h"
#include "../ort/OomInjection.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-lexicon.h"
#include "sherpa-onnx-tts-accepts-text.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-tts.h"
#include "init/SoRequiredPaths.h"
#include "ort/ProviderLadder.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>

#ifdef __ANDROID__
#include <android/log.h>
#define LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:tts", __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:tts", __VA_ARGS__)
#elif defined(__APPLE__)
#define LOGI(...)                                                       \
  do {                                                                  \
    std::fprintf(stderr, "[SherpaOnnx:tts] ");                          \
    std::fprintf(stderr, __VA_ARGS__);                                  \
    std::fprintf(stderr, "\n");                                         \
  } while (0)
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

bool HasPhonemeOrTokenInput(const std::optional<VoiceCloneOptions>& cloning) {
    return cloning.has_value() &&
        (!cloning->phoneme_codepoints.empty() || !cloning->tokens.empty());
}

void ApplyPhonemesToGc(
    sherpa_onnx::cxx::GenerationConfig& gc,
    const VoiceCloneOptions& vo
) {
    gc.phoneme_codepoints = vo.phoneme_codepoints;
    gc.tokens = vo.tokens;
}

bool ShouldRejectEmptyText(const std::string& text, bool allowEmpty) {
    if (!text.empty() || allowEmpty) return false;
    LOGE("TTS: Input text is empty");
    return true;
}

bool HasLiveTtsHandle(const std::optional<sherpa_onnx::cxx::OfflineTts>& tts) {
    return tts.has_value() && tts->Get() != nullptr;
}

bool VoiceCloneHasReferencePcm(const VoiceCloneOptions& options) {
    if (options.reference_sample_rate <= 0) return false;
    if (!options.reference_audio.empty()) return true;
    return options.reference_pcm != nullptr && options.reference_pcm_count > 0;
}

void AssignVoiceCloneReference(sherpa_onnx::cxx::GenerationConfig& gc,
                               const VoiceCloneOptions& options) {
    if (!options.reference_audio.empty()) {
        gc.reference_audio = options.reference_audio;
    } else if (options.reference_pcm != nullptr && options.reference_pcm_count > 0) {
        gc.reference_audio.assign(options.reference_pcm,
                                  options.reference_pcm + options.reference_pcm_count);
    }
}

/** Records why a generate call gave no audio; no-op when \p out is null. */
void SetGenerateError(TtsWrapper::AudioResult* out, const TtsGenerateError& error) {
    if (out == nullptr) return;
    out->errorCode = error.code;
    out->errorMessage = error.message;
}

}  // namespace

class TtsWrapper::Impl {
public:
    bool initialized = false;
    TtsEngineConfig config;
    TtsModelKind modelKind = TtsModelKind::kUnknown;
    /** TtsAcceptsText() of the loaded engine (see sherpa-onnx-tts-accepts-text.h). */
    bool acceptsText = true;
    std::optional<sherpa_onnx::cxx::OfflineTts> tts;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
};

TtsWrapper::TtsWrapper() : pImpl(std::make_unique<Impl>()) {
    LOGI("TtsWrapper created");
}

TtsWrapper::~TtsWrapper() {
    sherpaonnx::SoReleaseNoThrow([this] { release(); });
    LOGI("TtsWrapper destroyed");
}

const TtsEngineConfig& TtsWrapper::config() const {
    return pImpl->config;
}

bool TtsEngineConfigInvariants(const TtsEngineConfig& config, std::string* error) {
    if (config.kind == TtsModelKind::kUnknown) {
        *error = "TTS engine config: kind must be " + TtsModelKindChoices();
        return false;
    }
    const TtsValidationResult validation = ValidateTtsPaths(config.kind, config.paths, "the engine config");
    if (!validation.ok) {
        *error = FormatMissingRequiredKeys(
            TtsModelKindDisplayName(config.kind), "the engine config", validation.missingRequired);
        return false;
    }
    const char* broken = nullptr;
    if (config.numThreads < 1) broken = "numThreads >= 1";
    else if (config.maxNumSentences < 1) broken = "maxNumSentences >= 1";
    else if (!std::isfinite(config.silenceScale) || config.silenceScale < TtsInitDefaults::kSilenceScaleMin ||
             config.silenceScale > TtsInitDefaults::kSilenceScaleMax) broken = "silenceScale in [0.01, 10]";
    else if (!std::isfinite(config.noiseScale) || config.noiseScale < 0.f) broken = "noiseScale >= 0";
    else if (!std::isfinite(config.noiseScaleW) || config.noiseScaleW < 0.f) broken = "noiseScaleW >= 0";
    else if (!std::isfinite(config.lengthScale) || config.lengthScale <= 0.f) broken = "lengthScale > 0";
    else if (config.provider.empty()) broken = "a provider";
    if (broken != nullptr) {
        *error = std::string("TTS engine config: needs ") + broken;
        return false;
    }
    return true;
}

namespace {

/** Free memory in bytes the system reports (Linux / Android MemAvailable); -1 when unknown. */
int64_t AvailableMemoryBytes() {
#if defined(__ANDROID__) || defined(__linux__)
    std::FILE* f = std::fopen("/proc/meminfo", "r");
    if (f == nullptr) return -1;
    char line[256];
    int64_t result = -1;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        long long kb = 0;
        if (std::sscanf(line, "MemAvailable: %lld kB", &kb) == 1) {
            result = static_cast<int64_t>(kb) * 1024;
            break;
        }
    }
    std::fclose(f);
    return result;
#else
    return -1;
#endif
}

/** Free memory Zipvoice needs at load (encoder, decoder and vocoder next to each other). */
constexpr int64_t kZipvoiceMinFreeBytes = 800LL * 1024 * 1024;

/** Writes the model of `config` into the sherpa config. One switch for every model kind. */
void FillOfflineTtsConfig(const TtsEngineConfig& c, sherpa_onnx::cxx::OfflineTtsConfig* out) {
    const TtsModelPaths& p = c.paths;
    auto& m = out->model;
    m.num_threads = c.numThreads;
    m.debug = c.debug;
    switch (c.kind) {
        case TtsModelKind::kVits:
            m.vits.model = p.ttsModel;
            m.vits.tokens = p.tokens;
            if (!p.lexicon.empty()) m.vits.lexicon = p.lexicon;
            m.vits.noise_scale = c.noiseScale;
            m.vits.noise_scale_w = c.noiseScaleW;
            m.vits.length_scale = c.lengthScale;
            break;
        case TtsModelKind::kMatcha:
            m.matcha.acoustic_model = p.acousticModel;
            m.matcha.vocoder = p.vocoder;
            m.matcha.tokens = p.tokens;
            if (!p.lexicon.empty()) m.matcha.lexicon = p.lexicon;
            m.matcha.noise_scale = c.noiseScale;
            m.matcha.length_scale = c.lengthScale;
            break;
        case TtsModelKind::kKokoro:
            m.kokoro.model = p.ttsModel;
            m.kokoro.tokens = p.tokens;
            m.kokoro.voices = p.voices;
            if (!p.lexicon.empty()) m.kokoro.lexicon = p.lexicon;
            m.kokoro.length_scale = c.lengthScale;
            break;
        case TtsModelKind::kKitten:
            m.kitten.model = p.ttsModel;
            m.kitten.tokens = p.tokens;
            m.kitten.voices = p.voices;
            if (!p.lexicon.empty()) m.kitten.lexicon = p.lexicon;
            m.kitten.length_scale = c.lengthScale;
            break;
        case TtsModelKind::kZipvoice:
            m.zipvoice.encoder = p.encoder;
            m.zipvoice.decoder = p.decoder;
            m.zipvoice.vocoder = p.vocoder;
            m.zipvoice.tokens = p.tokens;
            if (!p.lexicon.empty()) m.zipvoice.lexicon = p.lexicon;
            break;
        case TtsModelKind::kPocket:
            m.pocket.lm_flow = p.lmFlow;
            m.pocket.lm_main = p.lmMain;
            m.pocket.encoder = p.encoder;
            m.pocket.decoder = p.decoder;
            m.pocket.text_conditioner = p.textConditioner;
            m.pocket.vocab_json = p.vocabJson;
            m.pocket.token_scores_json = p.tokenScoresJson;
            break;
        case TtsModelKind::kSupertonic:
            m.supertonic.duration_predictor = p.durationPredictor;
            m.supertonic.text_encoder = p.textEncoder;
            m.supertonic.vector_estimator = p.vectorEstimator;
            m.supertonic.vocoder = p.vocoder;
            m.supertonic.tts_json = p.ttsJson;
            m.supertonic.unicode_indexer = p.unicodeIndexer;
            m.supertonic.voice_style = p.voiceStyle;
            break;
        case TtsModelKind::kUnknown:
            break;
    }
    if (!c.ruleFsts.empty()) out->rule_fsts = c.ruleFsts;
    if (!c.ruleFars.empty()) out->rule_fars = c.ruleFars;
    out->max_num_sentences = c.maxNumSentences;
    out->silence_scale = c.silenceScale;
}

}  // namespace

TtsInitializeResult TtsWrapper::initialize(const TtsEngineConfig& config) {
    TtsInitializeResult result;

    if (pImpl->initialized) {
        release();
    }

    // The resolved config is checked, never clamped, so a wrong value is named instead of
    // silently changed.
    std::string invalid;
    if (!TtsEngineConfigInvariants(config, &invalid)) {
        result.error = invalid;
        LOGE("TTS init fail: %s", invalid.c_str());
        return result;
    }

    try {
        if (config.kind == TtsModelKind::kZipvoice) {
            // The three Zipvoice models next to each other need free memory: say so before the
            // load runs the device out of it.
            const int64_t available = AvailableMemoryBytes();
            if (available >= 0 && available < kZipvoiceMinFreeBytes) {
                result.outOfMemory = true;
                result.error =
                    "Not enough free memory to load the Zipvoice model (available: " +
                    std::to_string(available / (1024 * 1024)) +
                    " MB). Close other apps to free memory or use a smaller Zipvoice model that includes all "
                    "required components (encoder, decoder, and vocoder).";
                LOGE("%s", result.error.c_str());
                return result;
            }
        }

        sherpa_onnx::cxx::OfflineTtsConfig sherpaConfig;
        FillOfflineTtsConfig(config, &sherpaConfig);

        LOGI("TTS: kind=%s dir=%s lexicon=%s", TtsModelKindToString(config.kind), config.modelDir.c_str(),
             config.paths.lexicon.empty() ? "(empty)" : config.paths.lexicon.c_str());
        LOGI("TTS: Creating OfflineTts instance...");
        auto ladder = sherpa_onnx::RunProviderLadder(
            config.provider, "tts",
            [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                sherpaConfig.model.provider = step.engine_provider;
                SHERPAONNX_INJECT_OOM("tts", kInit);
                auto created = sherpa_onnx::cxx::OfflineTts::Create(sherpaConfig);
                if (created.Get() == nullptr) {
                    *error = sherpaonnx::NativeCreateNullMessage("OfflineTts::Create");
                    return false;
                }
                pImpl->tts = std::move(created);
                return true;
            },
            sherpa_onnx::EngineKind::kSherpa);
        result.providerReport = ladder.ReportJson();
        result.providerAttempts = std::move(ladder.attempts);
        if (!ladder.ok) {
            // Out of memory ends the attempt list and keeps its kind.
            result.outOfMemory = ladder.out_of_memory;
            result.providerFailed = ladder.provider_failed;
            result.error = ladder.out_of_memory
                ? std::string("Not enough memory to load the TTS model: ") + ladder.error
                : ladder.error;
            LOGE("[SherpaOnnx:init] tts Create Get()==null branch=reject");
            return result;
        }
        pImpl->executionProvider = ladder.execution_provider;
        result.executionProvider = ladder.execution_provider;
        LOGI("[SherpaOnnx:init] tts Create Get() ok");

        pImpl->initialized = true;
        pImpl->config = config;
        pImpl->modelKind = config.kind;
        pImpl->acceptsText = config.acceptsText;
        if (!config.acceptsTextReadError.empty()) {
            LOGE("TTS: %s; treating the model as having no character frontend", config.acceptsTextReadError.c_str());
        }
        result.acceptsText = pImpl->acceptsText;

        LOGI("TTS: Initialization successful (acceptsText=%d)", pImpl->acceptsText ? 1 : 0);
        LOGI("TTS: Sample rate: %d Hz", pImpl->tts.value().SampleRate());
        LOGI("TTS: Number of speakers: %d", pImpl->tts.value().NumSpeakers());

        result.success = true;
        return result;
    } catch (const std::exception& e) {
        const TtsGenerateError oom = TtsErrorFromException(e);
        result.outOfMemory = oom.code == kTtsErrorOom;
        result.error = result.outOfMemory
            ? std::string("Not enough memory to load the TTS model: ") + e.what()
            : std::string("TTS init exception: ") + e.what();
        LOGE("TTS: Exception during initialization: %s", e.what());
        return result;
    } catch (...) {
        result.error = "TTS: Unknown exception during initialization";
        LOGE("TTS: Unknown exception during initialization");
        return result;
    }
}

const std::string& TtsWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

TtsWrapper::AudioResult TtsWrapper::generate(
    const std::string& text,
    int32_t sid,
    float speed
) {
    AudioResult result;
    result.sampleRate = 0;

    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(&result, TtsErrorInstanceNotFound());
        return result;
    }

    if (text.empty()) {
        LOGE("TTS: Input text is empty");
        SetGenerateError(&result, TtsErrorEmptyText());
        return result;
    }

    if (!pImpl->acceptsText) {
        SetGenerateError(&result, TtsErrorLexiconMissing());
        return result;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        LOGI("TTS: Generating speech for text: %s (sid=%d, speed=%.2f)",
             text.c_str(), sid, speed);

        // The (text, sid, speed) overload of the engine builds a default GenerationConfig and so
        // ignores OfflineTtsConfig.silence_scale: the init level goes in explicitly.
        sherpa_onnx::cxx::GenerationConfig gc;
        gc.speed = speed;
        gc.sid = sid;
        gc.silence_scale = pImpl->config.silenceScale;
        auto audio = pImpl->tts.value().Generate(text, gc);

        result.samples = std::move(audio.samples);
        result.sampleRate = audio.sample_rate;

        if (result.samples.empty()) {
            SetGenerateError(&result, TtsErrorForEmptyOutput(pImpl->modelKind));
        }

        LOGI("TTS: Generated %zu samples at %d Hz",
             result.samples.size(), result.sampleRate);

        return result;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during generation: %s", e.what());
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return result;
    } catch (...) {
        LOGE("TTS: Unknown exception during generation");
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return result;
    }
}

TtsWrapper::AudioResult TtsWrapper::generate(
    const std::string& text,
    int32_t sid,
    float speed,
    int32_t numSteps
) {
    AudioResult result;
    result.sampleRate = 0;

    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(&result, TtsErrorInstanceNotFound());
        return result;
    }

    if (text.empty()) {
        LOGE("TTS: Input text is empty");
        SetGenerateError(&result, TtsErrorEmptyText());
        return result;
    }

    if (!pImpl->acceptsText) {
        SetGenerateError(&result, TtsErrorLexiconMissing());
        return result;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        LOGI("TTS: Generating speech for text: %s (sid=%d, speed=%.2f, num_steps=%d)",
             text.c_str(), sid, speed, numSteps);

        sherpa_onnx::cxx::GenerationConfig gc;
        gc.speed = speed;
        gc.sid = sid;
        gc.silence_scale = pImpl->config.silenceScale;
        gc.num_steps = numSteps;

        auto audio = pImpl->tts.value().Generate(text, gc);

        result.samples = std::move(audio.samples);
        result.sampleRate = audio.sample_rate;

        if (result.samples.empty()) {
            SetGenerateError(&result, TtsErrorForEmptyOutput(pImpl->modelKind));
        }

        LOGI("TTS: Generated %zu samples at %d Hz",
             result.samples.size(), result.sampleRate);

        return result;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during generation (numSteps): %s", e.what());
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return result;
    } catch (...) {
        LOGE("TTS: Unknown exception during generation (numSteps)");
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return result;
    }
}

TtsWrapper::AudioResult TtsWrapper::generate(
    const std::string& text,
    int32_t sid,
    float speed,
    const std::optional<VoiceCloneOptions>& cloning
) {
    if (cloning.has_value() &&
        !VoiceCloneHasReferencePcm(*cloning) &&
        (!cloning->extra.empty() || cloning->apply_num_steps || cloning->apply_silence_scale ||
         !cloning->phoneme_codepoints.empty() || !cloning->tokens.empty())) {
        AudioResult result;
        result.sampleRate = 0;

        if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
            LOGE("TTS: No usable engine.");
            SetGenerateError(&result, TtsErrorInstanceNotFound());
            return result;
        }

        if (ShouldRejectEmptyText(text, HasPhonemeOrTokenInput(cloning))) {
            SetGenerateError(&result, TtsErrorEmptyText());
            return result;
        }
        if (!pImpl->acceptsText && !HasPhonemeOrTokenInput(cloning)) {
            SetGenerateError(&result, TtsErrorLexiconMissing());
            return result;
        }

        try {
            SHERPAONNX_INJECT_OOM("tts", kRun);
            sherpa_onnx::cxx::GenerationConfig gc;
            gc.speed = speed;
            gc.sid = sid;
            // Always set: cloning->silence_scale is the caller's value or the engine's init level.
            gc.silence_scale = cloning->silence_scale;
            if (cloning->apply_num_steps) {
                gc.num_steps = cloning->num_steps;
            }
            if (!cloning->extra.empty()) {
                gc.extra = cloning->extra;
            }
            ApplyPhonemesToGc(gc, *cloning);
            auto audio = pImpl->tts.value().Generate(text, gc);
            result.samples = std::move(audio.samples);
            result.sampleRate = audio.sample_rate;
            if (result.samples.empty()) {
                SetGenerateError(&result, TtsErrorForEmptyOutput(pImpl->modelKind));
            }
            return result;
        } catch (const std::exception& e) {
            LOGE("TTS: Exception during generation (extra/numSteps): %s", e.what());
            SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
            return result;
        } catch (...) {
            LOGE("TTS: Unknown exception during generation (extra/numSteps)");
            SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
            return result;
        }
    }

    if (!cloning.has_value() || !VoiceCloneHasReferencePcm(*cloning)) {
        return generate(text, sid, speed);
    }

    AudioResult result;
    result.sampleRate = 0;

    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(&result, TtsErrorInstanceNotFound());
        return result;
    }

    if (ShouldRejectEmptyText(text, HasPhonemeOrTokenInput(cloning))) {
        SetGenerateError(&result, TtsErrorEmptyText());
        return result;
    }
    if (!pImpl->acceptsText && !HasPhonemeOrTokenInput(cloning)) {
        SetGenerateError(&result, TtsErrorLexiconMissing());
        return result;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        sherpa_onnx::cxx::GenerationConfig gc;
        gc.silence_scale = cloning->silence_scale;
        gc.speed = speed;
        gc.sid = sid;
        AssignVoiceCloneReference(gc, *cloning);
        gc.reference_sample_rate = cloning->reference_sample_rate;
        gc.reference_text = cloning->reference_text;
        gc.num_steps = cloning->num_steps;
        gc.extra = cloning->extra;
        ApplyPhonemesToGc(gc, *cloning);

        auto audio = pImpl->tts.value().Generate(text, gc);
        result.samples = std::move(audio.samples);
        result.sampleRate = audio.sample_rate;
        if (result.samples.empty()) {
            SetGenerateError(&result, TtsErrorForEmptyOutput(pImpl->modelKind));
        }
        LOGI("TTS: Generated (voice clone) %zu samples at %d Hz", result.samples.size(), result.sampleRate);
        return result;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during generation (clone): %s", e.what());
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return result;
    } catch (...) {
        LOGE("TTS: Unknown exception during generation (clone)");
        SetGenerateError(&result, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return result;
    }
}

namespace {
/**
 * Hands the model's complete audio to a caller that asked for it, and records
 * why when the model returned none.
 */
template <typename Generated>
void KeepFinalAudio(Generated& generated, TtsWrapper::AudioResult* finalAudio,
                    TtsModelKind kind) {
    if (finalAudio == nullptr) return;
    finalAudio->samples = std::move(generated.samples);
    finalAudio->sampleRate = generated.sample_rate;
    if (finalAudio->samples.empty()) {
        SetGenerateError(finalAudio, TtsErrorForEmptyOutput(kind));
    }
}

// ZipVoice runs all flow-matching steps of a sentence before it calls back. With step
// progress it also calls back after each step (n = 0 samples), so progress moves inside a
// sentence and a stop (callback returns 0) takes effect after the current step. A value the
// caller set in extra wins.
void EnableStepProgress(sherpa_onnx::cxx::GenerationConfig& gc, bool hasCallback,
                        TtsModelKind kind) {
    if (hasCallback && kind == TtsModelKind::kZipvoice &&
        gc.extra.find("step_progress") == gc.extra.end()) {
        gc.extra["step_progress"] = "1";
    }
}
}  // namespace

bool TtsWrapper::generateStream(
    const std::string& text,
    int32_t sid,
    float speed,
    const TtsStreamCallback& callback,
    AudioResult* finalAudio
) {
    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(finalAudio, TtsErrorInstanceNotFound());
        return false;
    }

    if (text.empty()) {
        LOGE("TTS: Input text is empty");
        SetGenerateError(finalAudio, TtsErrorEmptyText());
        return false;
    }

    if (!pImpl->acceptsText) {
        SetGenerateError(finalAudio, TtsErrorLexiconMissing());
        return false;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        LOGI("TTS: Streaming generation for text: %s (sid=%d, speed=%.2f)",
             text.c_str(), sid, speed);

        auto callbackCopy = callback;
        auto shim = [](const float *samples, int32_t numSamples, float progress, void *arg) -> int32_t {
            auto *cb = reinterpret_cast<TtsStreamCallback*>(arg);
            if (!cb || !(*cb)) return 0;
            return (*cb)(samples, numSamples, progress);
        };

        // Same as the non-streaming run: the (text, sid, speed, callback) overload ignores the init
        // level of silenceScale, the explicit GenerationConfig carries it.
        sherpa_onnx::cxx::GenerationConfig gc;
        gc.speed = speed;
        gc.sid = sid;
        gc.silence_scale = pImpl->config.silenceScale;
        auto generated = pImpl->tts.value().Generate(
            text,
            gc,
            callbackCopy ? shim : nullptr,
            callbackCopy ? &callbackCopy : nullptr
        );
        KeepFinalAudio(generated, finalAudio, pImpl->modelKind);

        return true;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during streaming generation: %s", e.what());
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return false;
    } catch (...) {
        LOGE("TTS: Unknown exception during streaming generation");
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return false;
    }
}

bool TtsWrapper::generateStream(
    const std::string& text,
    int32_t sid,
    float speed,
    const TtsStreamCallback& callback,
    int32_t numSteps,
    AudioResult* finalAudio
) {
    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(finalAudio, TtsErrorInstanceNotFound());
        return false;
    }

    if (text.empty()) {
        LOGE("TTS: Input text is empty");
        SetGenerateError(finalAudio, TtsErrorEmptyText());
        return false;
    }

    if (!pImpl->acceptsText) {
        SetGenerateError(finalAudio, TtsErrorLexiconMissing());
        return false;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        LOGI("TTS: Streaming generation for text: %s (sid=%d, speed=%.2f, num_steps=%d)",
             text.c_str(), sid, speed, numSteps);

        auto callbackCopy = callback;
        auto shim = [](const float *samples, int32_t numSamples, float progress, void *arg) -> int32_t {
            auto *cb = reinterpret_cast<TtsStreamCallback*>(arg);
            if (!cb || !(*cb)) return 0;
            return (*cb)(samples, numSamples, progress);
        };

        sherpa_onnx::cxx::GenerationConfig gc;
        gc.speed = speed;
        gc.sid = sid;
        gc.silence_scale = pImpl->config.silenceScale;
        gc.num_steps = numSteps;

        auto generated = pImpl->tts.value().Generate(
            text,
            gc,
            callbackCopy ? shim : nullptr,
            callbackCopy ? &callbackCopy : nullptr
        );
        KeepFinalAudio(generated, finalAudio, pImpl->modelKind);

        return true;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during streaming generation (numSteps): %s", e.what());
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return false;
    } catch (...) {
        LOGE("TTS: Unknown exception during streaming generation (numSteps)");
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return false;
    }
}

bool TtsWrapper::generateStream(
    const std::string& text,
    int32_t sid,
    float speed,
    const TtsStreamCallback& callback,
    const std::optional<VoiceCloneOptions>& cloning,
    AudioResult* finalAudio
) {
    if (cloning.has_value() &&
        !VoiceCloneHasReferencePcm(*cloning) &&
        (cloning->apply_num_steps || cloning->apply_silence_scale || !cloning->phoneme_codepoints.empty() ||
         !cloning->tokens.empty() || !cloning->extra.empty())) {
        if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
            LOGE("TTS: No usable engine.");
            SetGenerateError(finalAudio, TtsErrorInstanceNotFound());
            return false;
        }
        if (ShouldRejectEmptyText(text, HasPhonemeOrTokenInput(cloning))) {
            SetGenerateError(finalAudio, TtsErrorEmptyText());
            return false;
        }
        if (!pImpl->acceptsText && !HasPhonemeOrTokenInput(cloning)) {
            SetGenerateError(finalAudio, TtsErrorLexiconMissing());
            return false;
        }
        try {
            SHERPAONNX_INJECT_OOM("tts", kRun);
            auto callbackCopy = callback;
            auto shim = [](const float *samples, int32_t numSamples, float progress, void *arg) -> int32_t {
                auto *cb = reinterpret_cast<TtsStreamCallback*>(arg);
                if (!cb || !(*cb)) return 0;
                return (*cb)(samples, numSamples, progress);
            };
            sherpa_onnx::cxx::GenerationConfig gc;
            gc.speed = speed;
            gc.sid = sid;
            // Always set: cloning->silence_scale is the caller's value or the engine's init level.
            gc.silence_scale = cloning->silence_scale;
            if (cloning->apply_num_steps) {
                gc.num_steps = cloning->num_steps;
            }
            if (!cloning->extra.empty()) {
                gc.extra = cloning->extra;
            }
            EnableStepProgress(gc, callbackCopy != nullptr, pImpl->modelKind);
            ApplyPhonemesToGc(gc, *cloning);
            auto generated = pImpl->tts.value().Generate(
                text,
                gc,
                callbackCopy ? shim : nullptr,
                callbackCopy ? &callbackCopy : nullptr
            );
            KeepFinalAudio(generated, finalAudio, pImpl->modelKind);
            return true;
        } catch (const std::exception& e) {
            LOGE("TTS: Exception during streaming generation (extra/phonemes): %s", e.what());
            SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
            return false;
        } catch (...) {
            LOGE("TTS: Unknown exception during streaming generation (extra/phonemes)");
            SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
            return false;
        }
    }

    if (!cloning.has_value() || !VoiceCloneHasReferencePcm(*cloning)) {
        return generateStream(text, sid, speed, callback, finalAudio);
    }

    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        SetGenerateError(finalAudio, TtsErrorInstanceNotFound());
        return false;
    }

    if (ShouldRejectEmptyText(text, HasPhonemeOrTokenInput(cloning))) {
        SetGenerateError(finalAudio, TtsErrorEmptyText());
        return false;
    }
    if (!pImpl->acceptsText && !HasPhonemeOrTokenInput(cloning)) {
        SetGenerateError(finalAudio, TtsErrorLexiconMissing());
        return false;
    }

    try {
        SHERPAONNX_INJECT_OOM("tts", kRun);
        auto callbackCopy = callback;
        auto shim = [](const float *samples, int32_t numSamples, float progress, void *arg) -> int32_t {
            auto *cb = reinterpret_cast<TtsStreamCallback*>(arg);
            if (!cb || !(*cb)) return 0;
            return (*cb)(samples, numSamples, progress);
        };

        sherpa_onnx::cxx::GenerationConfig gc;
        gc.silence_scale = cloning->silence_scale;
        gc.speed = speed;
        gc.sid = sid;
        AssignVoiceCloneReference(gc, *cloning);
        gc.reference_sample_rate = cloning->reference_sample_rate;
        gc.reference_text = cloning->reference_text;
        gc.num_steps = cloning->num_steps;
        gc.extra = cloning->extra;
        EnableStepProgress(gc, callbackCopy != nullptr, pImpl->modelKind);
        ApplyPhonemesToGc(gc, *cloning);

        auto generated = pImpl->tts.value().Generate(
            text,
            gc,
            callbackCopy ? shim : nullptr,
            callbackCopy ? &callbackCopy : nullptr
        );
        KeepFinalAudio(generated, finalAudio, pImpl->modelKind);

        return true;
    } catch (const std::exception& e) {
        LOGE("TTS: Exception during streaming generation (clone): %s", e.what());
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromException(e), pImpl->executionProvider));
        return false;
    } catch (...) {
        LOGE("TTS: Unknown exception during streaming generation (clone)");
        SetGenerateError(finalAudio, TtsErrorUnderProvider(TtsErrorFromUnknownException(), pImpl->executionProvider));
        return false;
    }
}

int32_t TtsWrapper::getSampleRate() const {
    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        return 0;
    }
    return pImpl->tts.value().SampleRate();
}

int32_t TtsWrapper::getNumSpeakers() const {
    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: No usable engine.");
        return 0;
    }
    return pImpl->tts.value().NumSpeakers();
}

bool TtsWrapper::isInitialized() const {
    return pImpl->initialized;
}

bool TtsWrapper::acceptsText() const {
    return pImpl->initialized && pImpl->acceptsText;
}

void TtsWrapper::release() {
    if (pImpl->initialized) {
        pImpl->tts.reset();
        pImpl->initialized = false;
        pImpl->config = TtsEngineConfig();
        pImpl->modelKind = TtsModelKind::kUnknown;
        pImpl->acceptsText = true;
        LOGI("TTS: Resources released");
    }
}

TtsModelKind TtsWrapper::getModelKind() const {
    return pImpl->modelKind;
}

} // namespace sherpaonnx
