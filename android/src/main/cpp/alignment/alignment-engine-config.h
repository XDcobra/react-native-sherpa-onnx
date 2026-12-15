/**
 * alignment-engine-config.h
 *
 * The resolved config of one alignment engine (ResolveAlignmentInit, sherpa-onnx-alignment-init.h)
 * and the result of loading it (AlignmentEngine::Initialize, alignment-engine.h). Kept apart from
 * the engine so the init resolve (and its host test) needs no ONNX Runtime. Header-only.
 */

#ifndef SHERPA_ONNX_ALIGNMENT_ENGINE_CONFIG_H
#define SHERPA_ONNX_ALIGNMENT_ENGINE_CONFIG_H

#include "../ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-alignment-init-defaults.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sherpaonnx {

struct AlignmentEngineConfig {
  /**
   * False: an engine without a model (proportional, estimated and vad need none); the paths below
   * are empty and no model is loaded.
   */
  bool hasModel = false;
  std::string modelPath;
  /** Optional sidecar vocab.json; empty = a sidecar next to the model, else the English defaults. */
  std::string vocabPath;
  /** The provider attempt list as sent ("cpu" when unset). */
  std::string provider = AlignmentInitDefaults::kProvider;
  /** 0 = ONNX Runtime's default; otherwise >= 1. */
  int32_t numThreads = AlignmentInitDefaults::kNumThreads;
  /** The quantization hint of an auto init, as sent (echo; the detection already used it). */
  std::string quantization;
  /** The model folder of an auto init (the profile hint of the TS layer); empty for a custom init. */
  std::string modelDir;
  /** The model kind ("wav2vec2"); empty without a model. */
  std::string modelType;
};

/**
 * True when `config` holds every invariant the engine relies on (a model path when it has a model,
 * numThreads 0 or >= 1); else false with `*error` naming the broken one.
 */
inline bool AlignmentEngineConfigInvariants(const AlignmentEngineConfig& config, std::string* error) {
  const char* broken = nullptr;
  if (config.hasModel && config.modelPath.empty()) {
    broken = "a model path";
  } else if (config.numThreads < 0) {
    broken = "numThreads 0 or >= 1";
  }
  if (broken != nullptr) {
    *error = std::string("alignment engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

/** What loading an AlignmentEngineConfig reported (AlignmentEngine::Initialize never throws). */
struct AlignmentInitializeResult {
  bool success = false;
  /** The provider that runs (the attempt that created the session); empty without a model. */
  std::string executionProvider;
  /** The failure was a std::bad_alloc or an allocation-failure text (ALIGNMENT_OUT_OF_MEMORY). */
  bool outOfMemory = false;
  /** Every provider attempt failed and the last one was not cpu (ALIGNMENT_PROVIDER_FAILED). */
  bool providerFailed = false;
  std::string error;
  /** The attempt report of this init (ProviderLadderResult::ReportJson); "" before the attempt list. */
  std::string providerReport;
  std::vector<sherpa_onnx::ProviderAttemptInfo> providerAttempts;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ALIGNMENT_ENGINE_CONFIG_H
