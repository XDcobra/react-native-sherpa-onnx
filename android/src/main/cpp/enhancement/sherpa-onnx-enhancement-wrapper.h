#ifndef SHERPA_ONNX_ENHANCEMENT_WRAPPER_H
#define SHERPA_ONNX_ENHANCEMENT_WRAPPER_H

#include "sherpa-onnx-common.h"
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

class EnhancementWrapper {
public:
    EnhancementWrapper();
    ~EnhancementWrapper();

    EnhancementInitializeResult initialize(
        const std::string& modelDir,
        const std::string& modelType = "auto",
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

    EnhancementInitializeResult initializeCustom(
        const std::string& modelType,
        const EnhancementModelPaths& paths,
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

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

    EnhancementInitializeResult initialize(
        const std::string& modelDir,
        const std::string& modelType = "auto",
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

    EnhancementInitializeResult initializeCustom(
        const std::string& modelType,
        const EnhancementModelPaths& paths,
        int32_t numThreads = 1,
        const std::optional<std::string>& provider = std::nullopt,
        bool debug = false
    );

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
