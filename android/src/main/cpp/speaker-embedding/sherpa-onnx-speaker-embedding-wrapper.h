#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_WRAPPER_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-speaker-embedding-init-defaults.h"
#include "speaker-embedding-manager.h"
#include "speaker-embedding-runner.h"
#include "speaker-embedding-types.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct SpeakerEmbeddingInitializeResult {
  bool success = false;
  /** The engine failed with a C++ std::bad_alloc (SoInitErrorKind::kOutOfMemory). */
  bool outOfMemory = false;
  /** Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider). */
  bool providerFailed = false;
  std::string error;
  std::string modelType;
  int32_t dim = 0;
  std::vector<DetectedModel> detectedModels;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson): on a cache hit
   * the attempts that created the shared extractor; "" when no attempt list ran.
   */
  std::string providerReport;
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

/**
 * The resolved extractor config (ResolveSpeakerEmbeddingInit fills it; the defaults are the single
 * source, sherpa-onnx-speaker-embedding-init-defaults.h): the model kind and its path, the shared
 * rows and what the init reports back (the detected models). initialize() checks its invariants
 * and rejects a config that breaks one instead of clamping it.
 */
struct SpeakerEmbeddingEngineConfig {
  /** The canonical model kind ("wespeaker", "3d-speaker", "nemo"). */
  std::string modelType;
  SpeakerEmbeddingModelPaths paths;
  int32_t numThreads = SpeakerEmbeddingInitDefaults::kNumThreads;
  std::string provider = SpeakerEmbeddingInitDefaults::kProvider;
  bool debug = SpeakerEmbeddingInitDefaults::kDebug;
  std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (a known model kind with its model
 * path, numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
bool SpeakerEmbeddingEngineConfigInvariants(const SpeakerEmbeddingEngineConfig& config, std::string* error);

/**
 * PIMPL facade: init + compute via shared SpeakerEmbeddingRunner
 * registry. Compiled on Android and iOS (no jni.h).
 */
class SpeakerEmbeddingExtractorWrapper {
 public:
  SpeakerEmbeddingExtractorWrapper();
  ~SpeakerEmbeddingExtractorWrapper();

  SpeakerEmbeddingInitializeResult initialize(const SpeakerEmbeddingEngineConfig& config);

  /** Returns empty vector on failure; check lastError() / lastErrorCode(). */
  std::vector<float> computeFromSamples(
      const float* samples, int32_t numSamples, int32_t sampleRate,
      const speaker_embedding::CancelToken* cancel = nullptr);
  std::vector<float> computeFromSamples(const std::vector<float>& samples,
                                        int32_t sampleRate);

  int32_t dim() const;
  bool isInitialized() const;
  /** The execution provider that runs (the attempt that created the engine). */
  std::string executionProvider() const;
  std::string lastError() const;
  std::string lastErrorCode() const;
  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

/**
 * Thin PIMPL around SpeakerEmbeddingManagerCore for bridge compatibility.
 */
class SpeakerEmbeddingManagerWrapper {
 public:
  SpeakerEmbeddingManagerWrapper();
  ~SpeakerEmbeddingManagerWrapper();

  /** False (with `*outOfMemory` set when it was an allocation failure) when the manager could not be created. */
  bool create(int32_t dim, bool* outOfMemory = nullptr);
  bool add(const std::string& name, const std::vector<float>& flattened,
           int32_t count);
  bool remove(const std::string& name);
  std::string search(const std::vector<float>& embedding, float threshold);
  bool verify(const std::string& name, const std::vector<float>& embedding,
              float threshold);
  bool contains(const std::string& name);
  int32_t numSpeakers() const;
  std::vector<std::string> allSpeakers() const;
  /** nullopt = not found, empty name, or manager not ready. */
  std::optional<std::vector<float>> getEmbedding(const std::string& name) const;
  int32_t dim() const;
  bool isInitialized() const;
  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_WRAPPER_H
