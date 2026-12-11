/**
 * sherpa-onnx-tts-engine-wrapper.cpp
 *
 * Shared CXX OfflineTts wrapper for TTS (Android + iOS). Builds config from
 * TtsModelPaths, creates TTS instance, generates audio from text.
 */

#include "sherpa-onnx-tts-engine-wrapper.h"
#include "../ort/OomInjection.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-lexicon.h"
#include "sherpa-onnx-tts-accepts-text.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-tts.h"
#include "ort/ProviderLadder.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>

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

TtsModelKind ParseTtsModelTypeFromString(const std::string& modelType) {
    if (modelType == "vits") return TtsModelKind::kVits;
    if (modelType == "matcha") return TtsModelKind::kMatcha;
    if (modelType == "kokoro") return TtsModelKind::kKokoro;
    if (modelType == "kitten") return TtsModelKind::kKitten;
    if (modelType == "pocket") return TtsModelKind::kPocket;
    if (modelType == "zipvoice") return TtsModelKind::kZipvoice;
    if (modelType == "supertonic") return TtsModelKind::kSupertonic;
    return TtsModelKind::kUnknown;
}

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
    std::string modelDir;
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
    release();
    LOGI("TtsWrapper destroyed");
}

TtsInitializeResult TtsWrapper::initialize(
    const std::string& modelDir,
    const std::string& modelType,
    int32_t numThreads,
    bool debug,
    const std::optional<float>& noiseScale,
    const std::optional<float>& noiseScaleW,
    const std::optional<float>& lengthScale,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<int32_t>& maxNumSentences,
    const std::optional<float>& silenceScale,
    const std::optional<std::string>& provider,
    const std::optional<std::string>& lexiconLanguageId,
    const std::optional<std::string>& lexicon
) {
    TtsInitializeResult result;
    result.success = false;

    if (pImpl->initialized) {
        release();
    }

    if (modelDir.empty()) {
        LOGE("TTS: Model directory is empty");
        return result;
    }

    try {
        sherpa_onnx::cxx::OfflineTtsConfig config;
        config.model.num_threads = numThreads;
        config.model.debug = debug;
        const std::string requestedProvider =
            (provider.has_value() && !provider->empty()) ? *provider : "cpu";

        auto detect = DetectTtsModel(
            std::optional<std::string>(modelDir), std::nullopt, modelType);
        if (!detect.ok) {
            result.error = detect.error;
            LOGE("%s", detect.error.c_str());
            return result;
        }

        const bool explicitLexicon = lexicon.has_value() && !lexicon->empty();
        if (explicitLexicon) {
            // An explicit lexicon replaces what the pack ships: no detection, no language id.
            if (lexiconLanguageId.has_value() && !lexiconLanguageId->empty()) {
                result.error = "lexicon and lexiconLanguageId cannot be combined";
                LOGE("%s", result.error.c_str());
                return result;
            }
            const std::string invalid = ValidateExplicitTtsLexicon(detect.selectedKind, *lexicon);
            if (!invalid.empty()) {
                result.error = invalid;
                LOGE("%s", result.error.c_str());
                return result;
            }
            detect.paths.lexicon = *lexicon;
        } else {
            std::string lexiconPath = ResolveTtsLexiconPaths(
                detect.selectedKind,
                detect.lexiconLanguages,
                lexiconLanguageId.value_or(""));
            if (!lexiconPath.empty()) {
                detect.paths.lexicon = lexiconPath;
            } else if (lexiconLanguageId.has_value() && !lexiconLanguageId->empty()) {
                result.error = "lexiconLanguageId '" + *lexiconLanguageId + "' not found in detected lexiconLanguages";
                LOGE("%s", result.error.c_str());
                return result;
            }
        }

        switch (detect.selectedKind) {
            case TtsModelKind::kVits:
                config.model.vits.model = detect.paths.ttsModel;
                config.model.vits.tokens = detect.paths.tokens;
                if (!detect.paths.lexicon.empty()) {
                    config.model.vits.lexicon = detect.paths.lexicon;
                }
                if (noiseScale.has_value()) {
                    config.model.vits.noise_scale = *noiseScale;
                }
                if (noiseScaleW.has_value()) {
                    config.model.vits.noise_scale_w = *noiseScaleW;
                }
                if (lengthScale.has_value()) {
                    config.model.vits.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kMatcha:
                config.model.matcha.acoustic_model = detect.paths.acousticModel;
                config.model.matcha.vocoder = detect.paths.vocoder;
                config.model.matcha.tokens = detect.paths.tokens;
                if (!detect.paths.lexicon.empty()) {
                    config.model.matcha.lexicon = detect.paths.lexicon;
                }
                if (noiseScale.has_value()) {
                    config.model.matcha.noise_scale = *noiseScale;
                }
                if (lengthScale.has_value()) {
                    config.model.matcha.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kKokoro:
                config.model.kokoro.model = detect.paths.ttsModel;
                config.model.kokoro.tokens = detect.paths.tokens;
                config.model.kokoro.voices = detect.paths.voices;
                if (!detect.paths.lexicon.empty()) {
                    config.model.kokoro.lexicon = detect.paths.lexicon;
                }
                if (lengthScale.has_value()) {
                    config.model.kokoro.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kKitten:
                config.model.kitten.model = detect.paths.ttsModel;
                config.model.kitten.tokens = detect.paths.tokens;
                config.model.kitten.voices = detect.paths.voices;
                if (!detect.paths.lexicon.empty()) {
                    config.model.kitten.lexicon = detect.paths.lexicon;
                }
                if (lengthScale.has_value()) {
                    config.model.kitten.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kZipvoice:
                config.model.zipvoice.encoder = detect.paths.encoder;
                config.model.zipvoice.decoder = detect.paths.decoder;
                config.model.zipvoice.vocoder = detect.paths.vocoder;
                config.model.zipvoice.tokens = detect.paths.tokens;
                if (!detect.paths.lexicon.empty()) {
                    config.model.zipvoice.lexicon = detect.paths.lexicon;
                }
                // Limit peak RAM (same idea as Android Zipvoice init).
                config.model.num_threads = 1;
                break;
            case TtsModelKind::kPocket:
                config.model.pocket.lm_flow = detect.paths.lmFlow;
                config.model.pocket.lm_main = detect.paths.lmMain;
                config.model.pocket.encoder = detect.paths.encoder;
                config.model.pocket.decoder = detect.paths.decoder;
                config.model.pocket.text_conditioner = detect.paths.textConditioner;
                config.model.pocket.vocab_json = detect.paths.vocabJson;
                config.model.pocket.token_scores_json = detect.paths.tokenScoresJson;
                break;
            case TtsModelKind::kSupertonic:
                config.model.supertonic.duration_predictor = detect.paths.durationPredictor;
                config.model.supertonic.text_encoder = detect.paths.textEncoder;
                config.model.supertonic.vector_estimator = detect.paths.vectorEstimator;
                config.model.supertonic.vocoder = detect.paths.vocoder;
                config.model.supertonic.tts_json = detect.paths.ttsJson;
                config.model.supertonic.unicode_indexer = detect.paths.unicodeIndexer;
                config.model.supertonic.voice_style = detect.paths.voiceStyle;
                break;
            case TtsModelKind::kUnknown:
            default:
                result.error = "TTS: Unknown model type: " + modelType;
                LOGE("TTS: Unknown model type: %s", modelType.c_str());
                return result;
        }

        if (ruleFsts.has_value() && !ruleFsts->empty()) {
            config.rule_fsts = *ruleFsts;
        }
        if (ruleFars.has_value() && !ruleFars->empty()) {
            config.rule_fars = *ruleFars;
        }
        if (maxNumSentences.has_value() && *maxNumSentences >= 1) {
            config.max_num_sentences = *maxNumSentences;
        }
        if (silenceScale.has_value()) {
            config.silence_scale = *silenceScale;
        }

        LOGI("TTS: modelDir=%s lexicon=%s", modelDir.c_str(),
             detect.paths.lexicon.empty() ? "(empty)" : detect.paths.lexicon.c_str());
        LOGI("TTS: Creating OfflineTts instance...");
        const auto ladder = sherpa_onnx::RunProviderLadder(
            requestedProvider, "tts",
            [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                config.model.provider = step.engine_provider;
                SHERPAONNX_INJECT_OOM("tts", kInit);
                auto created = sherpa_onnx::cxx::OfflineTts::Create(config);
                if (created.Get() == nullptr) {
                    *error = sherpaonnx::NativeCreateNullMessage("OfflineTts::Create");
                    return false;
                }
                pImpl->tts = std::move(created);
                return true;
            },
                sherpa_onnx::EngineKind::kSherpa);
        result.providerReport = ladder.ReportJson();
        if (!ladder.ok) {
            // Out of memory ends the attempt list and keeps its code.
            result.error = ladder.out_of_memory
                ? std::string("Not enough memory to load the TTS model: ") + ladder.error
                : ladder.error;
            if (ladder.out_of_memory) result.errorCode = kTtsErrorOom;
            LOGE("[SherpaOnnx:init] tts Create Get()==null branch=reject");
            return result;
        }
        pImpl->executionProvider = ladder.execution_provider;
        result.executionProvider = ladder.execution_provider;
        LOGI("[SherpaOnnx:init] tts Create Get() ok");

        pImpl->initialized = true;
        pImpl->modelDir = modelDir;
        pImpl->modelKind = detect.selectedKind;
        {
            std::string readError;
            pImpl->acceptsText = TtsAcceptsText(
                detect.selectedKind, detect.paths.lexicon, detect.paths.ttsModel, &readError);
            if (!readError.empty()) LOGE("TTS: %s; treating the model as having no character frontend", readError.c_str());
        }
        result.acceptsText = pImpl->acceptsText;

        LOGI("TTS: Initialization successful (acceptsText=%d)", pImpl->acceptsText ? 1 : 0);
        LOGI("TTS: Sample rate: %d Hz", pImpl->tts.value().SampleRate());
        LOGI("TTS: Number of speakers: %d", pImpl->tts.value().NumSpeakers());

        result.success = true;
        result.detectedModels = detect.detectedModels;
        return result;
    } catch (const std::exception& e) {
        const TtsGenerateError oom = TtsErrorFromException(e);
        result.error = oom.code == kTtsErrorOom
            ? std::string("Not enough memory to load the TTS model: ") + e.what()
            : std::string("TTS init exception: ") + e.what();
        if (oom.code == kTtsErrorOom) result.errorCode = kTtsErrorOom;
        LOGE("TTS: Exception during initialization: %s", e.what());
        return result;
    } catch (...) {
        result.error = "TTS: Unknown exception during initialization";
        LOGE("TTS: Unknown exception during initialization");
        return result;
    }
}

TtsInitializeResult TtsWrapper::initializeCustom(
    const std::string& modelType,
    const TtsModelPaths& paths,
    int32_t numThreads,
    bool debug,
    const std::optional<float>& noiseScale,
    const std::optional<float>& noiseScaleW,
    const std::optional<float>& lengthScale,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<int32_t>& maxNumSentences,
    const std::optional<float>& silenceScale,
    const std::optional<std::string>& provider
) {
    TtsInitializeResult result;
    result.success = false;

    if (pImpl->initialized) {
        release();
    }

    const TtsModelKind selectedKind = ParseTtsModelTypeFromString(modelType);
    if (selectedKind == TtsModelKind::kUnknown) {
        result.error = "Unsupported custom TTS model type: " + modelType;
        LOGE("%s", result.error.c_str());
        return result;
    }

    auto validation = ValidateTtsPaths(selectedKind, paths, "custom");
    if (!validation.ok) {
        result.error = validation.error;
        LOGE("%s", result.error.c_str());
        return result;
    }

    try {
        sherpa_onnx::cxx::OfflineTtsConfig config;
        config.model.num_threads = numThreads;
        config.model.debug = debug;
        const std::string requestedProvider =
            (provider.has_value() && !provider->empty()) ? *provider : "cpu";

        switch (selectedKind) {
            case TtsModelKind::kVits:
                config.model.vits.model = paths.ttsModel;
                config.model.vits.tokens = paths.tokens;
                if (!paths.lexicon.empty()) {
                    config.model.vits.lexicon = paths.lexicon;
                }
                if (noiseScale.has_value()) {
                    config.model.vits.noise_scale = *noiseScale;
                }
                if (noiseScaleW.has_value()) {
                    config.model.vits.noise_scale_w = *noiseScaleW;
                }
                if (lengthScale.has_value()) {
                    config.model.vits.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kMatcha:
                config.model.matcha.acoustic_model = paths.acousticModel;
                config.model.matcha.vocoder = paths.vocoder;
                config.model.matcha.tokens = paths.tokens;
                if (!paths.lexicon.empty()) {
                    config.model.matcha.lexicon = paths.lexicon;
                }
                if (noiseScale.has_value()) {
                    config.model.matcha.noise_scale = *noiseScale;
                }
                if (lengthScale.has_value()) {
                    config.model.matcha.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kKokoro:
                config.model.kokoro.model = paths.ttsModel;
                config.model.kokoro.tokens = paths.tokens;
                config.model.kokoro.voices = paths.voices;
                if (!paths.lexicon.empty()) {
                    config.model.kokoro.lexicon = paths.lexicon;
                }
                if (lengthScale.has_value()) {
                    config.model.kokoro.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kKitten:
                config.model.kitten.model = paths.ttsModel;
                config.model.kitten.tokens = paths.tokens;
                config.model.kitten.voices = paths.voices;
                if (!paths.lexicon.empty()) {
                    config.model.kitten.lexicon = paths.lexicon;
                }
                if (lengthScale.has_value()) {
                    config.model.kitten.length_scale = *lengthScale;
                }
                break;
            case TtsModelKind::kZipvoice:
                config.model.zipvoice.encoder = paths.encoder;
                config.model.zipvoice.decoder = paths.decoder;
                config.model.zipvoice.vocoder = paths.vocoder;
                config.model.zipvoice.tokens = paths.tokens;
                if (!paths.lexicon.empty()) {
                    config.model.zipvoice.lexicon = paths.lexicon;
                }
                config.model.num_threads = 1;
                break;
            case TtsModelKind::kPocket:
                config.model.pocket.lm_flow = paths.lmFlow;
                config.model.pocket.lm_main = paths.lmMain;
                config.model.pocket.encoder = paths.encoder;
                config.model.pocket.decoder = paths.decoder;
                config.model.pocket.text_conditioner = paths.textConditioner;
                config.model.pocket.vocab_json = paths.vocabJson;
                config.model.pocket.token_scores_json = paths.tokenScoresJson;
                break;
            case TtsModelKind::kSupertonic:
                config.model.supertonic.duration_predictor = paths.durationPredictor;
                config.model.supertonic.text_encoder = paths.textEncoder;
                config.model.supertonic.vector_estimator = paths.vectorEstimator;
                config.model.supertonic.vocoder = paths.vocoder;
                config.model.supertonic.tts_json = paths.ttsJson;
                config.model.supertonic.unicode_indexer = paths.unicodeIndexer;
                config.model.supertonic.voice_style = paths.voiceStyle;
                break;
            case TtsModelKind::kUnknown:
            default:
                result.error = "TTS: Unknown model type: " + modelType;
                LOGE("TTS: Unknown model type: %s", modelType.c_str());
                return result;
        }

        if (ruleFsts.has_value() && !ruleFsts->empty()) {
            config.rule_fsts = *ruleFsts;
        }
        if (ruleFars.has_value() && !ruleFars->empty()) {
            config.rule_fars = *ruleFars;
        }
        if (maxNumSentences.has_value() && *maxNumSentences >= 1) {
            config.max_num_sentences = *maxNumSentences;
        }
        if (silenceScale.has_value()) {
            config.silence_scale = *silenceScale;
        }

        LOGI("TTS: Creating OfflineTts instance (custom init)...");
        const auto ladder = sherpa_onnx::RunProviderLadder(
            requestedProvider, "tts",
            [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                config.model.provider = step.engine_provider;
                SHERPAONNX_INJECT_OOM("tts", kInit);
                auto created = sherpa_onnx::cxx::OfflineTts::Create(config);
                if (created.Get() == nullptr) {
                    *error = sherpaonnx::NativeCreateNullMessage("OfflineTts::Create");
                    return false;
                }
                pImpl->tts = std::move(created);
                return true;
            },
                sherpa_onnx::EngineKind::kSherpa);
        result.providerReport = ladder.ReportJson();
        if (!ladder.ok) {
            // Out of memory ends the attempt list and keeps its code.
            result.error = ladder.out_of_memory
                ? std::string("Not enough memory to load the TTS model: ") + ladder.error
                : ladder.error;
            if (ladder.out_of_memory) result.errorCode = kTtsErrorOom;
            LOGE("[SherpaOnnx:init] tts custom Create Get()==null branch=reject");
            return result;
        }
        pImpl->executionProvider = ladder.execution_provider;
        result.executionProvider = ladder.execution_provider;
        LOGI("[SherpaOnnx:init] tts custom Create Get() ok");

        pImpl->initialized = true;
        pImpl->modelDir = "custom";
        pImpl->modelKind = selectedKind;
        {
            std::string readError;
            pImpl->acceptsText = TtsAcceptsText(
                selectedKind, paths.lexicon, paths.ttsModel, &readError);
            if (!readError.empty()) LOGE("TTS: %s; treating the model as having no character frontend", readError.c_str());
        }
        result.acceptsText = pImpl->acceptsText;

        LOGI("TTS: Custom initialization successful (acceptsText=%d)", pImpl->acceptsText ? 1 : 0);
        result.success = true;
        result.detectedModels.push_back({modelType, "custom"});
        return result;
    } catch (const std::exception& e) {
        const TtsGenerateError oom = TtsErrorFromException(e);
        result.error = oom.code == kTtsErrorOom
            ? std::string("Not enough memory to load the TTS model: ") + e.what()
            : std::string("TTS custom init exception: ") + e.what();
        if (oom.code == kTtsErrorOom) result.errorCode = kTtsErrorOom;
        LOGE("TTS: Exception during custom initialization: %s", e.what());
        return result;
    } catch (...) {
        result.error = "TTS: Unknown exception during custom initialization";
        LOGE("TTS: Unknown exception during custom initialization");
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(&result, TtsErrorNotInitialized());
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

        auto audio = pImpl->tts.value().Generate(text, sid, speed);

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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(&result, TtsErrorNotInitialized());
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
        (!cloning->extra.empty() || cloning->apply_num_steps ||
         !cloning->phoneme_codepoints.empty() || !cloning->tokens.empty())) {
        AudioResult result;
        result.sampleRate = 0;

        if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
            LOGE("TTS: Not initialized. Call initialize() first.");
            SetGenerateError(&result, TtsErrorNotInitialized());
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(&result, TtsErrorNotInitialized());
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(finalAudio, TtsErrorNotInitialized());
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

        auto generated = pImpl->tts.value().Generate(
            text,
            sid,
            speed,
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(finalAudio, TtsErrorNotInitialized());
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
        (cloning->apply_num_steps || !cloning->phoneme_codepoints.empty() ||
         !cloning->tokens.empty() || !cloning->extra.empty())) {
        if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
            LOGE("TTS: Not initialized. Call initialize() first.");
            SetGenerateError(finalAudio, TtsErrorNotInitialized());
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        SetGenerateError(finalAudio, TtsErrorNotInitialized());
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
        LOGE("TTS: Not initialized. Call initialize() first.");
        return 0;
    }
    return pImpl->tts.value().SampleRate();
}

int32_t TtsWrapper::getNumSpeakers() const {
    if (!pImpl->initialized || !HasLiveTtsHandle(pImpl->tts)) {
        LOGE("TTS: Not initialized. Call initialize() first.");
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
        pImpl->modelDir.clear();
        pImpl->modelKind = TtsModelKind::kUnknown;
        pImpl->acceptsText = true;
        LOGI("TTS: Resources released");
    }
}

TtsModelKind TtsWrapper::getModelKind() const {
    return pImpl->modelKind;
}

} // namespace sherpaonnx
