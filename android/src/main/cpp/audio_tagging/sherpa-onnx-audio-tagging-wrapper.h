#ifndef SHERPA_ONNX_AUDIO_TAGGING_WRAPPER_H
#define SHERPA_ONNX_AUDIO_TAGGING_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-audio-tagging-init-defaults.h"
#include "sherpa-onnx-model-detect.h"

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
  // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
  bool providerFailed = false;
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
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
 * The resolved engine config (ResolveAudioTaggingInit fills it; the defaults are the single
 * source, sherpa-onnx-audio-tagging-init-defaults.h): the model kind ("ced" | "zipformer") and its
 * paths, the shared rows and what the init reports back (the detected models). initialize() checks
 * its invariants and rejects a config that breaks one instead of clamping it.
 */
struct AudioTaggingEngineConfig {
  std::string modelType;
  AudioTaggingModelPaths paths;
  int32_t topK = AudioTaggingInitDefaults::kTopK;
  int32_t numThreads = AudioTaggingInitDefaults::kNumThreads;
  std::string provider = AudioTaggingInitDefaults::kProvider;
  bool debug = AudioTaggingInitDefaults::kDebug;
  std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (a known model type, the model and
 * labels paths, topK and numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
bool AudioTaggingEngineConfigInvariants(const AudioTaggingEngineConfig& config, std::string* error);

/**
 * Shared audio tagging engine (C API). The config is resolved before init (ResolveAudioTaggingInit).
 */
class AudioTaggingWrapper {
 public:
  AudioTaggingWrapper();
  ~AudioTaggingWrapper();

  AudioTaggingWrapper(const AudioTaggingWrapper&) = delete;
  AudioTaggingWrapper& operator=(const AudioTaggingWrapper&) = delete;

  AudioTaggingInitializeResult initialize(const AudioTaggingEngineConfig& config);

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
