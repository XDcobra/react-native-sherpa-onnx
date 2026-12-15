/**
 * sherpa-onnx-online-stt-engine-wrapper.h
 *
 * Shared CXX OnlineRecognizer wrapper for streaming STT (Android + iOS).
 * Manages recognizer instances and streams; distinct from offline
 * sherpa-onnx-stt-engine-wrapper and from model_detect validate-online-stt.
 */

#ifndef SHERPA_ONNX_ONLINE_STT_ENGINE_WRAPPER_H
#define SHERPA_ONNX_ONLINE_STT_ENGINE_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-online-stt-init-defaults.h"
#include "sherpa-onnx-online-stt-tail-padding.h"
#include "../ort/NativeRunGuard.h"
#include "sherpa-onnx-validate-online-stt.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {

struct OnlineSttEngineConfig;

/**
 * Value for the upstream OnlineModelConfig::model_type of an online STT kind.
 * Empty for transducers: upstream then reads model_type from the encoder metadata.
 */
std::string OnlineSttUpstreamModelType(const std::string& modelType);

/**
 * Encoder chunk size T (feature frames) of a CTC online model, read from its metadata without
 * ONNX Runtime: zipformer2_ctc "T", nemo_ctc "window_size". 0 for any other type (T-One has
 * none) or when the key is missing.
 */
int32_t OnlineSttCtcEncoderChunkFrames(const std::string& modelType, const std::string& modelPath);

struct OnlineSttInitResult {
    bool success = false;
    std::string error;
    /** The execution provider that runs: the bare name of the attempt that created the engine. */
    std::string executionProvider = "cpu";
    /** STT_OUT_OF_MEMORY for a std::bad_alloc, STT_INVALID_ARGUMENT for a path rule; empty for a general failure. */
    std::string errorCode;
    /** Every provider attempt failed and the last was not cpu (STT_PROVIDER_FAILED). */
    bool providerFailed = false;
    /**
     * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
     * attempt list ran (the init failed before it). The bridge reads it from here.
     */
    std::string providerReport;
    std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct OnlineSttStreamResult {
    std::string text;
    std::vector<std::string> tokens;
    /** Token start times in µs (sherpa's float seconds, rounded once here). */
    std::vector<int64_t> timestampsUs;
    /**
     * Position of the current segment's first frame on the stream timeline, in
     * µs (sherpa's OnlineRecognizerResult::start_time). Token times are
     * relative to it. -1 when the model reports no token times.
     */
    int64_t startTimeUs = -1;
    bool isEndpoint = false;
};

/**
 * Wrapper for sherpa-onnx OnlineRecognizer (streaming STT).
 * One wrapper per instanceId; multiple streams per instance.
 */
class OnlineSttWrapper {
public:
    OnlineSttWrapper();
    ~OnlineSttWrapper();

    /**
     * Loads the engine of a resolved config (ResolveOnlineSttInit, sherpa-onnx-online-stt-init.h):
     * the config is complete (defaults, clamps, model paths), nothing here detects or defaults.
     * A config that breaks its invariants (OnlineSttEngineConfigInvariants) is rejected. A
     * non-empty `bpeVocab` wins over the bpe vocabulary of the model paths. The registry hands
     * this call a fresh wrapper, so the old engine of the id is already released.
     */
    OnlineSttInitResult initialize(const OnlineSttEngineConfig& config);

    /**
     * Creates a stream. Returns false on failure; when `failure` is given it
     * reports a native exception (outOfMemory for a std::bad_alloc).
     */
    bool createStream(const std::string& streamId, const std::string& hotwords,
                      NativeRunFailure* failure = nullptr);
    void acceptWaveform(const std::string& streamId, int32_t sampleRate, const float* samples, size_t n);
    void inputFinished(const std::string& streamId);
    void decode(const std::string& streamId);
    bool isReady(const std::string& streamId);
    OnlineSttStreamResult getResult(const std::string& streamId);
    bool isEndpoint(const std::string& streamId);
    void resetStream(const std::string& streamId);
    void releaseStream(const std::string& streamId);
    void unload();
    /** The engine registry's name for unload (common/init/SoEngineRegistry.h). */
    void release() { unload(); }
    int32_t getSampleRate() const;
    /** Encoder chunk size T (frames) read from the encoder metadata at init; 0 when the family has none. */
    int32_t encoderChunkFrames() const;
    /**
     * Zero samples to append at the end of the audio, before inputFinished:
     * max(0.8 s, (T + 2) frames). See OnlineSttTailPadSamples.
     */
    size_t tailPadSamples() const;

    bool isInitialized() const;
    /** The execution provider that runs (the attempt that created the engine). */
    const std::string& executionProvider() const;

private:
    struct Impl;
    std::unique_ptr<Impl> pImpl;
};

} // namespace sherpaonnx

#endif // SHERPA_ONNX_ONLINE_STT_ENGINE_WRAPPER_H
