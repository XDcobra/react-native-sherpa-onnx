#ifndef SHERPA_ONNX_STREAMING_DIARIZATION_WRAPPER_H
#define SHERPA_ONNX_STREAMING_DIARIZATION_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-diarization-init-defaults.h"
#include "streaming-diarizer-interface.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sherpaonnx {

struct StreamingDiarizationSegmentDto {
  float start = 0.0f;
  float end = 0.0f;
  int32_t speaker = 0;
};

struct StreamingDiarizationInitResult {
  bool success = false;
  std::string error;
  std::string errorCode;
  /** The engine failed with a C++ std::bad_alloc (SoInitErrorKind::kOutOfMemory). */
  bool outOfMemory = false;
  /** Every provider attempt failed and the last was not cpu (kProvider). */
  bool providerFailed = false;
  /** The core rejected a value of the config (kInvalidOption). */
  bool invalidArgument = false;
  int32_t sampleRate = 16000;
  int32_t maxSpeakers = 4;
  int32_t feedSamples = 160000;
  int32_t strideSamples = 158720;
  float latencySeconds = 10.0f;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  /** The attempt report of this init (ProviderLadderResult::ReportJson); "" when none ran. */
  std::string providerReport;
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct StreamingDiarizationFeedResult {
  bool success = false;
  std::string error;
  std::string errorCode;
  std::vector<StreamingDiarizationSegmentDto> segments;
};

/**
 * The resolved streaming engine config (ResolveStreamingDiarizationInit fills it; the defaults are
 * the single source, sherpa-onnx-diarization-init-defaults.h). Durations are in seconds, the
 * padding in microseconds (the wrapper converts it for the post-processor). initialize() checks
 * its invariants and rejects a config that breaks one instead of clamping it.
 */
struct StreamingDiarizationEngineConfig {
  std::string modelPath;
  std::string metadataPath;
  int32_t numThreads = StreamingDiarizationInitDefaults::kNumThreads;
  std::string provider = StreamingDiarizationInitDefaults::kProvider;
  bool debug = StreamingDiarizationInitDefaults::kDebug;
  float onset = StreamingDiarizationInitDefaults::kOnset;
  float offset = StreamingDiarizationInitDefaults::kOffset;
  int32_t padOnsetUs = StreamingDiarizationInitDefaults::kPadOnsetUs;
  int32_t padOffsetUs = StreamingDiarizationInitDefaults::kPadOffsetUs;
  float minDurationOn = StreamingDiarizationInitDefaults::kMinDurationOnMs / 1000.0f;
  float minDurationOff = StreamingDiarizationInitDefaults::kMinDurationOffMs / 1000.0f;
  int32_t medianWindow = StreamingDiarizationInitDefaults::kMedianWindow;
  int32_t chunkLen = StreamingDiarizationInitDefaults::kChunkLen;
  int32_t rightContext = StreamingDiarizationInitDefaults::kRightContext;
  int32_t fifoLen = StreamingDiarizationInitDefaults::kFifoLen;
  std::string latencyPreset;
};

/**
 * True when `config` holds every invariant initialize() needs (the model path, onset / offset in
 * [0, 1], non-negative padding and durations, medianWindow >= 1, numThreads >= 1, a provider);
 * else false with `*error` naming the broken one.
 */
bool StreamingDiarizationEngineConfigInvariants(const StreamingDiarizationEngineConfig& config,
                                                std::string* error);

/**
 * Portable C++ facade over streaming diarization engines.
 * Manages audio buffer accumulation, window sliding, lifecycle, and thread safety.
 * No platform-specific includes (JNI or ObjC) — compiled on Android, iOS, and host.
 */
class StreamingDiarizationWrapper {
 public:
  StreamingDiarizationWrapper();
  ~StreamingDiarizationWrapper();

  StreamingDiarizationInitResult initialize(const StreamingDiarizationEngineConfig& config);

  StreamingDiarizationFeedResult feed(const float* samples, size_t count);
  StreamingDiarizationFeedResult flush();
  void reset();
  void release();
  bool isInitialized() const;
  /** The execution provider that runs (the attempt that created the engine). */
  std::string executionProvider() const;

  int32_t getSampleRate() const;
  int32_t getFeedSamples() const;
  int32_t getStrideSamples() const;
  float getLatency() const;

 private:
  mutable std::mutex mutex_;
  std::unique_ptr<sherpaonnx::diarization::IStreamingDiarizer> diarizer_;

  std::vector<float> audio_buffer_;
  int64_t elapsed_samples_ = 0;
};

} // namespace sherpaonnx

#endif // SHERPA_ONNX_STREAMING_DIARIZATION_WRAPPER_H
