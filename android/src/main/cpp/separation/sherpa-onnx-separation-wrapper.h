#ifndef SHERPA_ONNX_SEPARATION_WRAPPER_H
#define SHERPA_ONNX_SEPARATION_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-separation-init-defaults.h"
#include "SeparationProgressThrottle.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct SeparationInitializeResult {
    /** The execution provider that runs: the bare name of the attempt that created the engine. */
    std::string executionProvider = "cpu";
    bool success = false;
    // The engine failed with a C++ std::bad_alloc (map to SEPARATION_OUT_OF_MEMORY).
    bool outOfMemory = false;
    // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
    bool providerFailed = false;
    std::vector<DetectedModel> detectedModels;
    std::string error;
    std::string modelType;
    int32_t sampleRate = 0;
    int32_t numStems = 0;
    /**
     * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
     * attempt list ran (the init failed before it). The bridge reads it from here.
     */
    std::string providerReport;
    std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct SeparationStemAudio {
    std::vector<float> samples;
    int32_t sampleRate = 0;
};

struct SeparationProcessResult {
    /** SEPARATION_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
    std::string errorCode;
    bool success = false;
    // The engine failed with a C++ std::bad_alloc (map to SEPARATION_OUT_OF_MEMORY).
    bool outOfMemory = false;
    std::string error;
    std::vector<SeparationStemAudio> stems;
};

/**
 * The resolved engine config (ResolveSeparationInit fills it; the defaults are the single source,
 * sherpa-onnx-separation-init-defaults.h): the model kind and its paths, the shared rows and what
 * the init reports back (the detected models). initialize() checks its invariants and rejects a
 * config that breaks one instead of clamping it.
 */
struct SeparationEngineConfig {
    /** The canonical model kind ("spleeter", "uvr"). */
    std::string modelType;
    SeparationModelPaths paths;
    int32_t numThreads = SeparationInitDefaults::kNumThreads;
    std::string provider = SeparationInitDefaults::kProvider;
    bool debug = SeparationInitDefaults::kDebug;
    std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (a known model kind with its
 * required paths, numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
bool SeparationEngineConfigInvariants(const SeparationEngineConfig& config, std::string* error);

class SeparationWrapper {
public:
    SeparationWrapper();
    ~SeparationWrapper();

    SeparationInitializeResult initialize(const SeparationEngineConfig& config);

    SeparationProcessResult processMonoSamples(
        const float* monoSamples,
        int32_t numSamples,
        int32_t sampleRate,
        const SeparationProgressFn& onProgress = nullptr
    );

    SeparationProcessResult processMonoSamples(
        const std::vector<float>& monoSamples,
        int32_t sampleRate,
        const SeparationProgressFn& onProgress = nullptr
    );

    int32_t getSampleRate() const;
    int32_t getNumStems() const;
    bool isInitialized() const;
    /** The execution provider that runs (the attempt that created the engine). */
    const std::string& executionProvider() const;
    void release();

private:
    class Impl;
    std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SEPARATION_WRAPPER_H
