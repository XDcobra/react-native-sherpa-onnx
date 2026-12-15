/**
 * sherpa-onnx-tts-engine-wrapper.h
 *
 * Shared CXX OfflineTts wrapper for TTS (Android + iOS).
 */

#ifndef SHERPA_ONNX_TTS_ENGINE_WRAPPER_H
#define SHERPA_ONNX_TTS_ENGINE_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "OptionMap.h"
#include "SoRunTracker.h"
#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-tts-init-defaults.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {

/** Voice cloning / zero-shot options for Zipvoice and Pocket (matches JS referenceAudio + referenceSampleRate + optional fields). */
struct VoiceCloneOptions {
    std::vector<float> reference_audio;
    /** Non-owning PCM used when reference_audio is empty. reference_keepalive keeps that storage alive. */
    const float* reference_pcm = nullptr;
    int32_t reference_pcm_count = 0;
    std::shared_ptr<void> reference_keepalive;
    int32_t reference_sample_rate = 0;
    std::string reference_text;
    int32_t num_steps = TtsInitDefaults::kNumSteps;
    /** When true, non-clone GenerationConfig path must set `num_steps` (even if extra is empty). */
    bool apply_num_steps = false;
    float silence_scale = TtsInitDefaults::kSilenceScale;
    /**
     * When true, the caller set silenceScale (it takes the GenerationConfig path even without
     * extra / numSteps). The GenerationConfig path always applies `silence_scale`: the caller's
     * value, or the init level of the engine when the caller did not set it.
     */
    bool apply_silence_scale = false;
    std::unordered_map<std::string, std::string> extra;
    std::vector<std::vector<int32_t>> phoneme_codepoints;
    std::vector<std::vector<std::string>> tokens;
};

/**
 * The resolved engine config (ResolveTtsInit fills it; the defaults are the single source,
 * sherpa-onnx-tts-init-defaults.h). initialize() checks its invariants and rejects a config that
 * breaks one instead of clamping it.
 */
struct TtsEngineConfig {
    TtsModelKind kind = TtsModelKind::kUnknown;
    /** The model files, the resolved lexicon included. */
    TtsModelPaths paths;
    /** The model directory of an auto init; "custom" for a custom one. */
    std::string modelDir;
    int32_t numThreads = TtsInitDefaults::kNumThreads;
    std::string provider = TtsInitDefaults::kProvider;
    bool debug = TtsInitDefaults::kDebug;
    int32_t maxNumSentences = TtsInitDefaults::kMaxNumSentences;
    float silenceScale = TtsInitDefaults::kSilenceScale;
    float noiseScale = TtsInitDefaults::kNoiseScale;
    float noiseScaleW = TtsInitDefaults::kNoiseScaleW;
    float lengthScale = TtsInitDefaults::kLengthScale;
    std::string ruleFsts;
    std::string ruleFars;
    /** The options as the caller sent them (an explicit lexicon, a lexicon language): kept for the update. */
    std::string lexicon;
    std::string lexiconLanguageId;
    /** TtsAcceptsText() of the resolved lexicon and model (see sherpa-onnx-tts-accepts-text.h). */
    bool acceptsText = true;
    /** Why the VITS metadata could not be read ("" when it could): logged at init, the model then has no character frontend. */
    std::string acceptsTextReadError;
    /** What the init found: one entry for an auto init, the model type for a custom one. */
    std::vector<DetectedModel> detectedModels;
    /**
     * The request that produced this config (the envelope and the option rows, the path map),
     * kept so updateTtsParams resolves the same request again with other noise / length scales.
     */
    OptionMap requestOptions;
    OptionMap requestModelPaths;
};

/**
 * True when `config` holds every invariant initialize() needs (a known kind with its required
 * model paths, numThreads / maxNumSentences >= 1, a silenceScale in [0.01, 10], a lengthScale > 0, finite noise scales >= 0, a provider); else false
 * with `*error` naming the broken one.
 */
bool TtsEngineConfigInvariants(const TtsEngineConfig& config, std::string* error);

/**
 * Result of TTS initialization.
 */
struct TtsInitializeResult {
    bool success = false;
    /** When success is false, a readable message. */
    std::string error;
    /** The engine failed with an out of memory error (SoInitErrorKind::kOutOfMemory). */
    bool outOfMemory = false;
    /** Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider). */
    bool providerFailed = false;
    /** The execution provider that runs: the bare name of the attempt that created the engine. */
    std::string executionProvider = "cpu";
    /**
     * Whether the engine can convert plain text to tokens (see sherpa-onnx-tts-accepts-text.h).
     * False e.g. for a lexicon model started without a lexicon: synthesis then needs
     * tokens or phonemes and rejects plain text with TTS_LEXICON_MISSING.
     */
    bool acceptsText = true;
    /**
     * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
     * attempt list ran (the init failed before it). The bridge reads it from here.
     */
    std::string providerReport;
    std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

/**
 * Wrapper class for sherpa-onnx OfflineTts.
 */
/**
 * The cancellable batch generations of each TTS instance (template v2.5): a generation with an
 * operationId registers here before it leases the engine, and its progress hook stops at the next
 * chunk when the run is stopped (destroy / re-init quiesce, module shutdown). The run rejects
 * TTS_CANCELLED. A generation without an operationId has no cancel hook and finishes on its lease.
 */
inline so_run::Tracker& TtsRuns() {
  static auto* tracker = new so_run::Tracker;
  return *tracker;
}

class TtsWrapper {
public:
    TtsWrapper();
    ~TtsWrapper();

    TtsWrapper(const TtsWrapper&) = delete;
    TtsWrapper& operator=(const TtsWrapper&) = delete;

    /** Loads the engine of a resolved config (ResolveTtsInit); release-before-load is the registry's job. */
    TtsInitializeResult initialize(const TtsEngineConfig& config);

    /** The config of the loaded engine (an empty config before a successful initialize). */
    const TtsEngineConfig& config() const;

    /** The execution provider that runs (cpu after a fallback). */
    const std::string& executionProvider() const;

    struct AudioResult {
        std::vector<float> samples;  // Audio samples in range [-1.0, 1.0]
        int32_t sampleRate;          // Sample rate in Hz
        /**
         * Set when samples is empty: a stable code (see sherpa-onnx-tts-generate-error.h,
         * e.g. TTS_OUT_OF_MEMORY, TTS_EMPTY_OUTPUT) and a readable message. Empty otherwise.
         */
        std::string errorCode;
        std::string errorMessage;
    };

    using TtsStreamCallback = std::function<int32_t(
        const float *samples,
        int32_t numSamples,
        float progress
    )>;

    AudioResult generate(
        const std::string& text,
        int32_t sid = 0,
        float speed = 1.0f
    );

    /** Non-clone path with explicit flow-/diffusion steps via GenerationConfig.num_steps. */
    AudioResult generate(
        const std::string& text,
        int32_t sid,
        float speed,
        int32_t numSteps
    );

    /**
     * When cloning is set (non-empty reference_audio and reference_sample_rate > 0), calls
     * OfflineTts::Generate(text, GenerationConfig). Otherwise same as generate(text, sid, speed).
     */
    AudioResult generate(
        const std::string& text,
        int32_t sid,
        float speed,
        const std::optional<VoiceCloneOptions>& cloning
    );

    /**
     * Streams chunks to \p callback (progress, live playback). When \p finalAudio is set
     * it receives the model's complete audio, which keeps the pauses between sentences and
     * silence scaling that the chunks alone do not carry.
     */
    bool generateStream(
        const std::string& text,
        int32_t sid,
        float speed,
        const TtsStreamCallback& callback,
        AudioResult* finalAudio = nullptr
    );

    /** Non-clone streaming with explicit num_steps via GenerationConfig. */
    bool generateStream(
        const std::string& text,
        int32_t sid,
        float speed,
        const TtsStreamCallback& callback,
        int32_t numSteps,
        AudioResult* finalAudio = nullptr
    );

    /** Pocket: streaming with reference audio. Zipvoice + cloning is not supported (match Android). */
    bool generateStream(
        const std::string& text,
        int32_t sid,
        float speed,
        const TtsStreamCallback& callback,
        const std::optional<VoiceCloneOptions>& cloning,
        AudioResult* finalAudio = nullptr
    );

    int32_t getSampleRate() const;

    int32_t getNumSpeakers() const;

    bool isInitialized() const;

    /** Same as TtsInitializeResult::acceptsText for the loaded engine. */
    bool acceptsText() const;

    /** Model kind from last successful initialize() (for voice-cloning validation). */
    TtsModelKind getModelKind() const;

    void release();

private:
    class Impl;
    std::unique_ptr<Impl> pImpl;
};

} // namespace sherpaonnx

#endif // SHERPA_ONNX_TTS_ENGINE_WRAPPER_H
