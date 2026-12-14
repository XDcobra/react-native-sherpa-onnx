/**
 * sherpa-onnx-online-stt-engine-wrapper.h
 *
 * Shared CXX OnlineRecognizer wrapper for streaming STT (Android + iOS).
 * Manages recognizer instances and streams; distinct from offline
 * sherpa-onnx-stt-engine-wrapper and from model_detect validate-online-stt.
 */

#ifndef SHERPA_ONNX_ONLINE_STT_ENGINE_WRAPPER_H
#define SHERPA_ONNX_ONLINE_STT_ENGINE_WRAPPER_H

#include "sherpa-onnx-online-stt-init-defaults.h"
#include "sherpa-onnx-online-stt-tail-padding.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-validate-online-stt.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {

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
    /** STT_OUT_OF_MEMORY for a std::bad_alloc; empty for a general failure. */
    std::string errorCode;
    /**
     * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
     * attempt list ran (the init failed before it). The bridge reads it from here.
     */
    std::string providerReport;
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
     * `request.modelingUnit` ("cjkchar", "bpe", "cjkchar+bpe"; empty = sherpa-onnx default "cjkchar")
     * and `request.bpeVocab` set how hotwords are tokenized. A non-empty `bpeVocab` wins over
     * `paths.bpeVocab` (custom) and over a `bpe.vocab` found in `modelDir` (auto; used only for a
     * BPE unit). Every unset field of `request` takes its OnlineSttInitDefaults value here.
     */
    OnlineSttInitResult initialize(const std::string& modelDir, const OnlineSttInitRequest& request);

    OnlineSttInitResult initializeCustom(const OnlineSttModelPaths& paths,
                                         const OnlineSttInitRequest& request);

    /**
     * Creates a stream. Returns false on failure; when `failure` is given it
     * says why (code STT_OUT_OF_MEMORY for a std::bad_alloc).
     */
    bool createStream(const std::string& streamId, const std::string& hotwords,
                      SttNativeFailure* failure = nullptr);
    void acceptWaveform(const std::string& streamId, int32_t sampleRate, const float* samples, size_t n);
    void inputFinished(const std::string& streamId);
    void decode(const std::string& streamId);
    bool isReady(const std::string& streamId);
    OnlineSttStreamResult getResult(const std::string& streamId);
    bool isEndpoint(const std::string& streamId);
    void resetStream(const std::string& streamId);
    void releaseStream(const std::string& streamId);
    void unload();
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
