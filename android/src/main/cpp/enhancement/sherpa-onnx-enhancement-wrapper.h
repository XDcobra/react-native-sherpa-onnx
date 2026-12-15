#ifndef SHERPA_ONNX_ENHANCEMENT_WRAPPER_H
#define SHERPA_ONNX_ENHANCEMENT_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-common.h"
#include "sherpa-onnx-enhancement-init-defaults.h"
#include "sherpa-onnx-model-detect.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct EnhancementInitializeResult {
    bool success = false;
    // The engine failed with a C++ std::bad_alloc (map to ENHANCEMENT_OUT_OF_MEMORY).
    bool outOfMemory = false;
    // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
    bool providerFailed = false;
    std::vector<DetectedModel> detectedModels;
    std::string error;
    std::string modelType;
    int32_t sampleRate = 0;
    int32_t frameShiftInSamples = 0;
    /** The execution provider that runs: the bare name of the attempt that created the engine. */
    std::string executionProvider = "cpu";
    /**
     * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
     * attempt list ran (the init failed before it). The bridge reads it from here.
     */
    std::string providerReport;
    std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct EnhancedAudioResult {
    std::vector<float> samples;
    int32_t sampleRate = 0;
    // Non-empty when the engine threw (Run / execution-provider / OOM error).
    std::string error;
    /** ENHANCEMENT_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
    std::string errorCode;
    // The engine failed with a C++ std::bad_alloc (map to ENHANCEMENT_OUT_OF_MEMORY).
    bool outOfMemory = false;
};

struct SetVoiceSampleResult {
    bool success = false;
    // The engine failed with a C++ std::bad_alloc (map to ENHANCEMENT_OUT_OF_MEMORY).
    bool outOfMemory = false;
    /** The engine itself failed (not a rejected sample): ENHANCEMENT_FAILED unless errorCode is set. */
    bool engineFailed = false;
    std::string error;
    /** ENHANCEMENT_PROVIDER_FAILED when the online engine failed under a provider other than cpu, else "". */
    std::string errorCode;
};

/**
 * The resolved engine config (ResolveEnhancementInit fills it; the defaults are the single source,
 * sherpa-onnx-enhancement-init-defaults.h): the model kind and its paths, the shared rows and what
 * the init reports back (the detected models). initialize() checks its invariants and rejects a
 * config that breaks one instead of clamping it. The offline and the streaming engine take the
 * same config.
 */
struct EnhancementEngineConfig {
    /** The canonical model kind ("gtcrn", "dpdfnet", "voxlock"). */
    std::string modelType;
    EnhancementModelPaths paths;
    int32_t numThreads = EnhancementInitDefaults::kNumThreads;
    std::string provider = EnhancementInitDefaults::kProvider;
    bool debug = EnhancementInitDefaults::kDebug;
    std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (a known model kind with its
 * required paths, numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
bool EnhancementEngineConfigInvariants(const EnhancementEngineConfig& config, std::string* error);

class EnhancementWrapper {
public:
    EnhancementWrapper();
    ~EnhancementWrapper();

    EnhancementInitializeResult initialize(const EnhancementEngineConfig& config);

    EnhancedAudioResult runSamples(const float* samples, int32_t numSamples, int32_t sampleRate);
    EnhancedAudioResult runSamples(const std::vector<float>& samples, int32_t sampleRate);

    SetVoiceSampleResult setVoiceSample(const float* samples, int32_t numSamples, int32_t sampleRate);
    SetVoiceSampleResult setVoiceSample(
        const std::vector<float>& samples,
        int32_t sampleRate
    );

    int32_t getSampleRate() const;

    bool isInitialized() const;
    /** The execution provider that runs (the attempt that created the engine). */
    const std::string& executionProvider() const;

    void release();

private:
    class Impl;
    std::unique_ptr<Impl> pImpl;
};

class OnlineEnhancementWrapper {
public:
    OnlineEnhancementWrapper();
    ~OnlineEnhancementWrapper();

    EnhancementInitializeResult initialize(const EnhancementEngineConfig& config);

    EnhancedAudioResult runSamples(const float* samples, int32_t numSamples, int32_t sampleRate);
    EnhancedAudioResult runSamples(const std::vector<float>& samples, int32_t sampleRate);
    EnhancedAudioResult flush();
    void reset();
    SetVoiceSampleResult setVoiceSample(const float* samples, int32_t numSamples, int32_t sampleRate);
    SetVoiceSampleResult setVoiceSample(
        const std::vector<float>& samples,
        int32_t sampleRate
    );

    int32_t getSampleRate() const;
    int32_t getFrameShiftInSamples() const;

    bool isInitialized() const;
    /** The execution provider that runs (the attempt that created the engine). */
    const std::string& executionProvider() const;

    void release();

private:
    class Impl;
    std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ENHANCEMENT_WRAPPER_H
