#ifndef SHERPA_ONNX_VAD_ENGINE_WRAPPER_H
#define SHERPA_ONNX_VAD_ENGINE_WRAPPER_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sherpaonnx {

struct VadEngineInitializeResult {
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to VAD_OUT_OF_MEMORY).
  bool outOfMemory = false;
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
};

struct VadEngineSegment {
  int32_t startSample = 0;
  int32_t endSample = 0;
  /** Segment length in µs (int64: long recordings overflow 32 bits). */
  int64_t durationUs = 0;
};

struct VadEngineConfig {
  std::string modelType;  // "silero_vad" | "ten_vad"
  std::string modelPath;
  int32_t sampleRate = 16000;
  int32_t numThreads = 1;
  std::string provider = "cpu";
  bool debug = false;
  double scoreThreshold = 0.5;
  int32_t minSilenceDurationMs = 250;
  int32_t minSpeechDurationMs = 250;
  int32_t maxSpeechDurationMs = 5000;
  int32_t windowSize = 512;
  float bufferSizeSeconds = 30.0f;
};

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
