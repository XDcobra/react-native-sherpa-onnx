#ifndef SHERPA_ONNX_AUDIO_TAGGING_WRAPPER_H
#define SHERPA_ONNX_AUDIO_TAGGING_WRAPPER_H

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct AudioTaggingEvent {
  std::string name;
  int32_t index = 0;
  float prob = 0.f;
};

struct AudioTaggingInitializeResult {
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to AUDIO_TAGGING_OUT_OF_MEMORY).
  bool outOfMemory = false;
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
};

struct AudioTaggingComputeResult {
  /** AUDIO_TAGGING_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
  std::string errorCode;
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to AUDIO_TAGGING_OUT_OF_MEMORY).
  bool outOfMemory = false;
  std::string error;
  std::vector<AudioTaggingEvent> events;
};

/**
 * Shared audio tagging engine (C API). Paths are resolved by JS/detect before init.
 * modelType: "ced" | "zipformer"
 */
class AudioTaggingWrapper {
 public:
  AudioTaggingWrapper();
  ~AudioTaggingWrapper();

  AudioTaggingWrapper(const AudioTaggingWrapper&) = delete;
  AudioTaggingWrapper& operator=(const AudioTaggingWrapper&) = delete;

  AudioTaggingInitializeResult initialize(const std::string& modelType,
                                          const std::string& modelPath,
                                          const std::string& labelsPath,
                                          int32_t topK = 5,
                                          int32_t numThreads = 1,
                                          const std::string& provider = "cpu",
                                          bool debug = false);

  AudioTaggingComputeResult compute(const float* samples, int32_t numSamples,
                                    int32_t sampleRate,
                                    std::optional<int32_t> topKOverride = std::nullopt);

  AudioTaggingComputeResult compute(const std::vector<float>& samples,
                                    int32_t sampleRate,
                                    std::optional<int32_t> topKOverride = std::nullopt);

  int32_t defaultTopK() const;

  /** The execution provider that runs (the attempt that created the engine). */
  const std::string& executionProvider() const;
  bool isInitialized() const;

  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif
