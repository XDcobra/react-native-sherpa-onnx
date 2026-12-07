#ifndef SHERPA_ONNX_SLID_WRAPPER_H
#define SHERPA_ONNX_SLID_WRAPPER_H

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
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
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
 * Shared Whisper SLID engine (C API). Paths are resolved by JS/detect before init.
 */
class SpokenLanguageIdWrapper {
 public:
  SpokenLanguageIdWrapper();
  ~SpokenLanguageIdWrapper();

  SpokenLanguageIdWrapper(const SpokenLanguageIdWrapper&) = delete;
  SpokenLanguageIdWrapper& operator=(const SpokenLanguageIdWrapper&) = delete;

  SlidInitializeResult initialize(const std::string& encoder,
                                  const std::string& decoder,
                                  int32_t tailPaddings = -1,
                                  int32_t numThreads = 1,
                                  const std::string& provider = "cpu",
                                  bool debug = false);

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
