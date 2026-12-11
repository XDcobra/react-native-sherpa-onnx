#ifndef SHERPA_ONNX_SEPARATION_WRAPPER_H
#define SHERPA_ONNX_SEPARATION_WRAPPER_H

#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect.h"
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
};

struct SeparationStemAudio {
    std::vector<float> samples;
    int32_t sampleRate = 0;
};

/**
 * Progress of one separation pass: `done` of `total` upstream steps (UVR: chunks, Spleeter:
 * 512-frame chunks). Called on the thread that runs the pass, at most about once per percent and
 * always for the last step. The pass cannot be cancelled from here: upstream ignores the
 * callback's return value.
 */
using SeparationProgressFn = std::function<void(int32_t done, int32_t total)>;

struct SeparationProcessResult {
    /** SEPARATION_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
    std::string errorCode;
    bool success = false;
    // The engine failed with a C++ std::bad_alloc (map to SEPARATION_OUT_OF_MEMORY).
    bool outOfMemory = false;
    std::string error;
    std::vector<SeparationStemAudio> stems;
};

class SeparationWrapper {
public:
    SeparationWrapper();
    ~SeparationWrapper();

    SeparationInitializeResult initialize(
        const std::string& modelDir,
        const std::string& modelType = "auto",
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

    SeparationInitializeResult initializeCustom(
        const std::string& modelType,
        const SeparationModelPaths& paths,
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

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
