#ifndef SHERPA_ONNX_KWS_ENGINE_WRAPPER_H
#define SHERPA_ONNX_KWS_ENGINE_WRAPPER_H

#include "sherpa-onnx-kws-init.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#if __has_include(<sherpa-onnx/c-api/c-api.h>)
#include <sherpa-onnx/c-api/c-api.h>
#elif __has_include("sherpa-onnx/c-api/c-api.h")
#include "sherpa-onnx/c-api/c-api.h"
#else
#include "../../../third_party/sherpa-onnx/sherpa-onnx/c-api/c-api.h"
#endif

namespace sherpaonnx {

struct KwsEngineInitResult {
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  bool success = false;
  // The engine failed with a C++ std::bad_alloc (map to KWS_OUT_OF_MEMORY).
  bool outOfMemory = false;
  // Every provider attempt failed and the last one was not cpu (SoInitErrorKind::kProvider).
  bool providerFailed = false;
  std::string error;
  /**
   * The attempt report of this init (ProviderLadderResult::ReportJson); "" when no
   * attempt list ran (the init failed before it). The bridge reads it from here.
   */
  std::string providerReport;
};

struct KwsEngineStreamResult {
  std::string keyword;
  std::vector<std::string> tokens;
  /** Token start times and the keyword start in µs (sherpa's float seconds, rounded here). */
  std::vector<int64_t> timestampsUs;
  int64_t startUs = 0;
};

/**
 * Shared KeywordSpotter (C API). The config is resolved before init (sherpa-onnx-kws-init.h).
 * Hard-coded: model_type=zipformer2, sample_rate=16000, feature_dim=80.
 */
class KwsEngineWrapper {
 public:
  KwsEngineWrapper() = default;
  ~KwsEngineWrapper();

  KwsEngineWrapper(const KwsEngineWrapper&) = delete;
  KwsEngineWrapper& operator=(const KwsEngineWrapper&) = delete;

  /**
   * Loads the spotter from a resolved config (ResolveKwsInit, or a caller that builds one itself):
   * the invariants are checked (KwsEngineConfigInvariants), nothing is clamped or re-parsed here.
   */
  KwsEngineInitResult initialize(const KwsEngineConfig& config);

  /** Frees the streams and the spotter (the registry calls it when the engine is released). */
  void release();
  bool isInitialized() const;
  /** The execution provider that runs (the attempt that created the engine). */
  const std::string& executionProvider() const;
  int32_t getSampleRate() const;

  bool createStream(const std::string& streamId, const std::string& keywords);
  void acceptWaveform(
      const std::string& streamId,
      int32_t sampleRate,
      const float* samples,
      size_t n);
  void inputFinished(const std::string& streamId);
  bool isReady(const std::string& streamId);
  void decode(const std::string& streamId);
  KwsEngineStreamResult getResult(const std::string& streamId);
  void resetStream(const std::string& streamId);
  void releaseStream(const std::string& streamId);

 private:
  const SherpaOnnxOnlineStream* getStream(const std::string& streamId) const;

  const SherpaOnnxKeywordSpotter* spotter_ = nullptr;
  int32_t sampleRate_ = 16000;
  std::unordered_map<std::string, const SherpaOnnxOnlineStream*> streams_;
  std::string executionProvider_ = "cpu";
};

}  // namespace sherpaonnx

#endif
