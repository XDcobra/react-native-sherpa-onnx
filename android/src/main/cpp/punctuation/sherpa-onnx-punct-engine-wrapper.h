#ifndef SHERPA_ONNX_PUNCT_ENGINE_WRAPPER_H
#define SHERPA_ONNX_PUNCT_ENGINE_WRAPPER_H

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-punctuation-init-defaults.h"

#include "../ort/ProviderAttemptInfo.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sherpaonnx {

struct PunctuationInitializeResult {
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to PUNCTUATION_OUT_OF_MEMORY).
  bool outOfMemory = false;
  // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
  bool providerFailed = false;
  std::string error;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
  // Keep structured attempts for success payloads. Rejections still use the report.
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

struct PunctuationAddResult {
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to PUNCTUATION_OUT_OF_MEMORY).
  bool outOfMemory = false;
  std::string error;
  /** PUNCTUATION_PROVIDER_FAILED when the run failed under a provider other than cpu, else "". */
  std::string errorCode;
  std::string text;
};

/**
 * The resolved config of an offline (CT-Transformer) engine (ResolvePunctuationOfflineInit fills
 * it; the defaults are the single source, sherpa-onnx-punctuation-init-defaults.h). initialize()
 * checks its invariants and rejects a config that breaks one instead of clamping it.
 */
struct PunctuationOfflineEngineConfig {
  std::string ctTransformerPath;
  int32_t numThreads = PunctuationInitDefaults::kNumThreads;
  std::string provider = PunctuationInitDefaults::kProvider;
  bool debug = PunctuationInitDefaults::kDebug;
  /** What the init reports back: the model type and the models detected (or "custom"). */
  std::string modelType;
  std::vector<DetectedModel> detectedModels;
};

/** The resolved config of an online (CNN-BiLSTM + BPE vocab) engine; same rules as the offline one. */
struct PunctuationOnlineEngineConfig {
  std::string cnnBilstmPath;
  std::string bpeVocabPath;
  int32_t numThreads = PunctuationInitDefaults::kNumThreads;
  std::string provider = PunctuationInitDefaults::kProvider;
  bool debug = PunctuationInitDefaults::kDebug;
  std::string modelType;
  std::vector<DetectedModel> detectedModels;
};

/**
 * True when `config` holds every invariant initialize() needs (the model path(s), numThreads >= 1,
 * a provider); else false with `*error` naming the broken one.
 */
bool PunctuationOfflineEngineConfigInvariants(const PunctuationOfflineEngineConfig& config, std::string* error);
bool PunctuationOnlineEngineConfigInvariants(const PunctuationOnlineEngineConfig& config, std::string* error);

/**
 * Shared offline punctuation (CT-Transformer) via C API.
 * The config is resolved before init (ResolvePunctuationOfflineInit).
 */
class OfflinePunctuationWrapper {
 public:
  OfflinePunctuationWrapper();
  ~OfflinePunctuationWrapper();

  OfflinePunctuationWrapper(const OfflinePunctuationWrapper&) = delete;
  OfflinePunctuationWrapper& operator=(const OfflinePunctuationWrapper&) =
      delete;

  PunctuationInitializeResult initialize(const PunctuationOfflineEngineConfig& config);

  PunctuationAddResult addPunctuation(const std::string& text);

  /** The execution provider that runs (the attempt that created the engine). */
  const std::string& executionProvider() const;
  bool isInitialized() const;

  void release();

 private:
  class Impl;
  std::unique_ptr<Impl> pImpl;
};

/**
 * Shared online punctuation (CNN-BiLSTM + BPE) via C API.
 * The config is resolved before init (ResolvePunctuationOnlineInit).
 */
class OnlinePunctuationWrapper {
 public:
  OnlinePunctuationWrapper();
  ~OnlinePunctuationWrapper();

  OnlinePunctuationWrapper(const OnlinePunctuationWrapper&) = delete;
  OnlinePunctuationWrapper& operator=(const OnlinePunctuationWrapper&) = delete;

  PunctuationInitializeResult initialize(const PunctuationOnlineEngineConfig& config);

  /**
   * The model sees no text after the last word and rarely marks it. Pass
   * closeFinalSentence for a piece known to end a sentence (a sentence-boundary cut, the
   * end of the input) so it ends with a full stop (punct_text::CloseFinalSentence); leave
   * it off for sentence-boundary probing and for pieces cut mid-sentence.
   */
  PunctuationAddResult addPunctuation(const std::string& text,
                                      bool closeFinalSentence = false);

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
