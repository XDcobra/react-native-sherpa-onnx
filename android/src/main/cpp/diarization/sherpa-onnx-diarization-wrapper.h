#ifndef SHERPA_ONNX_DIARIZATION_WRAPPER_H
#define SHERPA_ONNX_DIARIZATION_WRAPPER_H

#include "../ort/ProviderAttemptInfo.h"
#include "SoRunTracker.h"
#include "sherpa-onnx-diarization-init-defaults.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct DiarizationInitializeResult {
  bool success = false;
  std::string error;
  std::string errorCode;
  /** The engine failed with a C++ std::bad_alloc (SoInitErrorKind::kOutOfMemory). */
  bool outOfMemory = false;
  /** Every provider attempt of a model failed and the last was not cpu (kProvider). */
  bool providerFailed = false;
  /** The core rejected a value of the config (kInvalidOption). */
  bool invalidArgument = false;
  int32_t sampleRate = 0;
  int32_t embeddingDim = 0;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  /**
   * The attempt report of this init: both models' attempts, each with its `model`
   * (`segmentation`, `embedding`); "" when none ran.
   */
  std::string providerReport;
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct DiarizationSegmentDto {
  float start = 0.f;
  float end = 0.f;
  int32_t speaker = 0;
  /** [-1, 1] when computed; kUnavailableConfidence (-2) when not. */
  float confidence = -2.f;
};

struct DiarizationProcessResult {
  bool success = false;
  std::string error;
  std::string errorCode;
  std::vector<DiarizationSegmentDto> segments;
  int32_t numSpeakers = 0;
  int32_t sampleRate = 0;
  std::vector<int32_t> speakersPerFrame;
};

struct DiarizationClusterEmbeddingDto {
  int32_t speaker = 0;
  std::vector<float> embedding;
};

struct DiarizationProgressDto {
  float fraction = 0.f;
  std::string phase;
  int32_t current = 0;
  int32_t total = 0;
};

using DiarizationProgressFn =
    std::function<void(const DiarizationProgressDto&)>;

/**
 * The resolved offline engine config (ResolveDiarizationInit fills it; the defaults are the single
 * source, sherpa-onnx-diarization-init-defaults.h). Durations are in seconds (the rows convert the
 * public milliseconds once). initialize() checks its invariants and rejects a config that breaks
 * one instead of clamping it.
 */
struct DiarizationEngineConfig {
  std::string segmentationModel;
  std::string embeddingModel;
  float windowShiftRatio = DiarizationInitDefaults::kWindowShiftRatio;
  int32_t numClusters = DiarizationInitDefaults::kNumClusters;
  float threshold = DiarizationInitDefaults::kThreshold;
  bool computeConfidence = DiarizationInitDefaults::kComputeConfidence;
  float minDurationOn = DiarizationInitDefaults::kMinDurationOnMs / 1000.0f;
  float minDurationOff = DiarizationInitDefaults::kMinDurationOffMs / 1000.0f;
  float minActiveRatio = DiarizationInitDefaults::kMinActiveRatio;
  int32_t numThreads = DiarizationInitDefaults::kNumThreads;
  std::string provider = DiarizationInitDefaults::kProvider;
  bool debug = DiarizationInitDefaults::kDebug;
};

/**
 * True when `config` holds every invariant initialize() needs (both model paths, a window shift
 * ratio in (0, 1], a finite threshold, non-negative durations, a min active ratio in [0, 1],
 * numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
inline bool DiarizationEngineConfigInvariants(const DiarizationEngineConfig& config, std::string* error) {
  const char* broken = nullptr;
  if (config.segmentationModel.empty()) broken = "a segmentationModel path";
  else if (config.embeddingModel.empty()) broken = "an embeddingModel path";
  else if (!(config.windowShiftRatio > 0.f && config.windowShiftRatio <= 1.f)) broken = "windowShiftRatio in (0, 1]";
  else if (!(std::isfinite(config.threshold) && config.threshold >= 0.f)) broken = "a finite threshold >= 0";
  else if (!(config.minDurationOn >= 0.f)) broken = "minDurationOn >= 0";
  else if (!(config.minDurationOff >= 0.f)) broken = "minDurationOff >= 0";
  else if (!(config.minActiveRatio >= 0.f && config.minActiveRatio <= 1.f)) broken = "minActiveRatio in [0, 1]";
  else if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Diarization engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

/**
 * The offline diarization runs of each instance (template v2.5): a run registers before it leases
 * the engine and reads its flag as its cancel hook; a destroy / re-init quiesce, a user cancel and
 * the module shutdown stop them (the run rejects DIARIZATION_CANCELLED). Shared by both platforms.
 */
inline so_run::Tracker& DiarizationRuns() {
  static auto* tracker = new so_run::Tracker;
  return *tracker;
}

/**
 * Portable PIMPL facade over the decomposed diarization C++ core.
 * No jni.h — compiled on Android and iOS.
 */
class DiarizationWrapper {
 public:
  DiarizationWrapper();
  ~DiarizationWrapper();

  DiarizationInitializeResult initialize(const DiarizationEngineConfig& config);

  /**
   * One offline run. `isCancelled` is the cancel hook of this run (a flag of DiarizationRuns();
   * polled between windows and embeddings): a true ends the run with kErrCancelled
   * (DIARIZATION_CANCELLED). The engine keeps no cancel state of its own, so a cancel that came
   * before the run started cannot be wiped by it.
   */
  DiarizationProcessResult processMonoSamples(
      const float* monoSamples, int32_t numSamples, int32_t sampleRate,
      bool includeOverlap, const DiarizationProgressFn& onProgress,
      const std::function<bool()>& isCancelled = {});

  DiarizationProcessResult processMonoSamples(
      const std::vector<float>& monoSamples, int32_t sampleRate,
      bool includeOverlap, const DiarizationProgressFn& onProgress,
      const std::function<bool()>& isCancelled = {});

  DiarizationProcessResult recluster(int32_t numClusters, float threshold,
                                     bool computeConfidence);

  std::vector<DiarizationClusterEmbeddingDto> getClusterEmbeddings() const;

  int32_t getSampleRate() const;
  bool isInitialized() const;
  /** The execution provider that runs (the attempt that created the engine). */
  std::string executionProvider() const;
  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_DIARIZATION_WRAPPER_H
