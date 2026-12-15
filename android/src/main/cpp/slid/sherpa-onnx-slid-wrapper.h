#ifndef SHERPA_ONNX_SLID_WRAPPER_H
#define SHERPA_ONNX_SLID_WRAPPER_H

#include "sherpa-onnx-language-id-init-defaults.h"
#include "sherpa-onnx-model-detect.h"

#include "../ort/ProviderAttemptInfo.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sherpaonnx {

struct SlidInitializeResult {
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to LANGUAGE_ID_OUT_OF_MEMORY).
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

struct SlidComputeResult {
  /** LANGUAGE_ID_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
  std::string errorCode;
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to LANGUAGE_ID_OUT_OF_MEMORY).
  bool outOfMemory = false;
  std::string lang;
  std::string error;
};

/**
 * The resolved engine config (ResolveLanguageIdInit fills it; the defaults are the single source,
 * sherpa-onnx-language-id-init-defaults.h): the model kind and its paths, the shared rows and what
 * the init reports back (the detected models). initialize() checks its invariants and rejects a
 * config that breaks one instead of clamping it.
 */
struct LanguageIdEngineConfig {
  /** The canonical model kind ("whisper"). */
  std::string modelType;
  LanguageIdModelPaths paths;
  int32_t tailPaddings = LanguageIdInitDefaults::kTailPaddings;
  int32_t numThreads = LanguageIdInitDefaults::kNumThreads;
  std::string provider = LanguageIdInitDefaults::kProvider;
  bool debug = LanguageIdInitDefaults::kDebug;
  std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (a known model kind, tailPaddings
 * >= -1 (-1 = the model's own), the encoder and decoder paths, numThreads >= 1, a provider); else false with `*error` naming the broken one.
 */
bool LanguageIdEngineConfigInvariants(const LanguageIdEngineConfig& config, std::string* error);

/**
 * Shared Whisper SLID engine (C API). The config is resolved before init (ResolveLanguageIdInit).
 */
class SpokenLanguageIdWrapper {
 public:
  SpokenLanguageIdWrapper();
  ~SpokenLanguageIdWrapper();

  SpokenLanguageIdWrapper(const SpokenLanguageIdWrapper&) = delete;
  SpokenLanguageIdWrapper& operator=(const SpokenLanguageIdWrapper&) = delete;

  SlidInitializeResult initialize(const LanguageIdEngineConfig& config);

  SlidComputeResult compute(const float* samples, int32_t numSamples,
                            int32_t sampleRate);

  SlidComputeResult compute(const std::vector<float>& samples,
                            int32_t sampleRate);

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
