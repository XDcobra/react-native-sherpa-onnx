#ifndef SHERPA_ONNX_VAD_ENGINE_WRAPPER_H
#define SHERPA_ONNX_VAD_ENGINE_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sherpa-onnx-vad-init-defaults.h"

namespace sherpaonnx {

struct VadEngineInitializeResult {
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (SoInitErrorKind::kOutOfMemory).
  bool outOfMemory = false;
  // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
  bool providerFailed = false;
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
  // Keep structured attempts for success payloads. Rejections still use the report.
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct VadEngineSegment {
  /** Sample positions in the stream (int64 like sherpa-onnx's SpeechSegment.start). */
  int64_t startSample = 0;
  int64_t endSample = 0;
  /** Segment length in µs (int64: long recordings overflow 32 bits). */
  int64_t durationUs = 0;
};

/**
 * A segment position as the 32-bit sample index the segment buffer stores. The VAD itself
 * keeps 64-bit positions; a position beyond INT32_MAX (a live session of about 37 h at
 * 16 kHz) saturates instead of wrapping to a negative or earlier value.
 */
inline int32_t VadPositionToSegmentSample(int64_t position) {
  if (position < 0) return 0;
  if (position > INT32_MAX) return INT32_MAX;
  return static_cast<int32_t>(position);
}

/**
 * Whether a flush first scores one zero-padded window: the detector scores whole windows only
 * and its Flush returns early without an open segment, so input that arrived since the last
 * flush and is not yet part of a segment would be dropped. With an open segment the detector's
 * Flush adds those samples itself (no padding).
 */
inline bool VadFlushNeedsPadWindow(bool speechOpen, int64_t realSamplesSinceFlush) {
  return !speechOpen && realSamplesSinceFlush > 0;
}

/**
 * The resolved engine config (ResolveVadInit fills it; the defaults are the single source,
 * sherpa-onnx-vad-init-defaults.h). initialize() checks its invariants and rejects a config that
 * breaks one instead of clamping it.
 */
struct VadEngineConfig {
  std::string modelType;  // "silero_vad" | "ten_vad"
  std::string modelPath;
  int32_t sampleRate = VadInitDefaults::kSampleRate;
  int32_t numThreads = VadInitDefaults::kNumThreads;
  std::string provider = VadInitDefaults::kProvider;
  bool debug = VadInitDefaults::kDebug;
  float scoreThreshold = VadInitDefaults::kScoreThreshold;
  int32_t minSilenceDurationMs = VadInitDefaults::kMinSilenceDurationMs;
  int32_t minSpeechDurationMs = VadInitDefaults::kMinSpeechDurationMs;
  int32_t maxSpeechDurationMs = VadInitDefaults::kMaxSpeechDurationMs;
  int32_t windowSize = VadInitDefaults::kWindowSizeSilero;
  float bufferSizeSeconds = VadInitDefaults::kBufferSizeSeconds;
};

/**
 * True when `config` holds every invariant initialize() needs (a model path, a known model type,
 * sampleRate / windowSize / numThreads >= 1, a finite scoreThreshold >= 0, durations >= 0, a
 * buffer > 0 s, a provider); else false with `*error` naming the broken one.
 */
bool VadEngineConfigInvariants(const VadEngineConfig& config, std::string* error);

/**
 * Shared VoiceActivityDetector (C API). Paths resolved by JS/detect before init.
 * modelType: "silero_vad" | "ten_vad"
 */
class VadEngineWrapper {
 public:
  VadEngineWrapper();
  ~VadEngineWrapper();

  VadEngineWrapper(const VadEngineWrapper&) = delete;
  VadEngineWrapper& operator=(const VadEngineWrapper&) = delete;

  VadEngineInitializeResult initialize(const VadEngineConfig& config);

  void acceptWaveform(const float* samples, int32_t n);
  /**
   * Ends the input: a speech start in the last partial window is kept only when the zero padded
   * window completes min_speech_duration (the padding is mapped out of positions).
   */
  void flush();
  void reset();  // Reset + Clear
  bool isSpeechDetected() const;
  std::vector<VadEngineSegment> popSegments();

  int32_t sampleRate() const;
  int32_t windowSize() const;

  bool isInitialized() const;
  /** The execution provider that runs (the attempt that created the engine). */
  const std::string& executionProvider() const;
  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif
