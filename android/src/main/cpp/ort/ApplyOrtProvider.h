/**
 * Execution providers for the SDK's own ONNX Runtime sessions (OCR,
 * alignment, pyannote, sortformer), in sherpa-onnx's fallback style:
 * - an EP that is missing or cannot be appended logs and stays on cpu;
 * - CoreML is tried with `ModelFormat=MLProgram` (iOS 15+), then
 *   `NeuralNetwork`, then cpu, decided by session creation, each step logged
 *   ("Failed to enable CoreML ... Fallback to ...").
 * The CoreML options come from CoreMlConfig (one option map for both layers).
 */
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ort/CoreMlConfig.h"

struct OrtApi;
struct OrtSession;
struct OrtSessionOptions;

#if defined(__has_include)
#if __has_include(<onnxruntime_cxx_api.h>)
#include <onnxruntime_cxx_api.h>
#define SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX 1
#elif __has_include(<onnxruntime/core/session/onnxruntime_cxx_api.h>)
#include <onnxruntime/core/session/onnxruntime_cxx_api.h>
#define SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX 1
#endif
#endif

namespace sherpa_onnx {

/** One provider configuration tried when a session is created. */
struct OrtProviderAttempt {
  /** `cpu`, `xnnpack`, `nnapi`, `coreml`, or the caller's unknown string. */
  std::string provider;
  /** CoreML only: the EP options; `ModelFormat` names the step. */
  OrtOptionMap coreml_options;
  /** Session keys of the caller's `coreml:<file>` (LogSeverityLevel, SessionConfig.<key>, ...). */
  OrtOptionMap session_keys;

  bool IsCoreMl() const { return provider == "coreml"; }
  /** For logs: `CoreML (ModelFormat=MLProgram)`, `cpu`, ... */
  std::string Describe() const;
};

/**
 * The attempts for `provider` and the model files it loads (files or
 * directories; they key the Core ML cache). CoreML: MLProgram (iOS 17+) ->
 * NeuralNetwork -> cpu; NeuralNetwork -> cpu below iOS 17 (Core ML aborts the
 * process while loading some ML Programs there) or when the caller asked for
 * NeuralNetwork; a caller's ModelFormat=MLProgram wins. xnnpack, nnapi: the provider, then cpu. cpu and every other
 * string (qnn needs its own artifacts): one attempt.
 */
std::vector<OrtProviderAttempt> PlanOrtProviderAttempts(std::string_view provider,
                                                        const std::vector<std::string>& model_paths);

/** Appends the attempt's EP to `options`. Never throws; a failure logs and leaves cpu. */
void ApplyOrtProviderAttempt(const OrtApi* api, OrtSessionOptions* options,
                             const OrtProviderAttempt& attempt);

/** The first attempt for `provider` without model files (no Core ML cache). `api` / `options` null is a no-op. */
void ApplyOrtProvider(const OrtApi* api, OrtSessionOptions* options, std::string_view provider);

/** Logs one fallback step in sherpa-onnx's style. */
void LogOrtProviderFallback(const OrtProviderAttempt& failed, const OrtProviderAttempt& next,
                            const char* what, const char* error);

/**
 * CoreML attempts only: logs how ONNX Runtime placed the session's nodes
 * ("CoreML <what>: <format> partitions=P nodes=M of N"), the GetCapability
 * summary that ONNX Runtime itself logs only at INFO / WARNING. Returns P, or
 * -1 when unknown / not CoreML.
 */
int LogOrtSessionPlacement(const OrtApi* api, const OrtSession* session,
                            const OrtProviderAttempt& attempt, const char* what);

#if defined(SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX)
inline void ApplyOrtProvider(Ort::SessionOptions& options, std::string_view provider) {
  ApplyOrtProvider(&Ort::GetApi(), static_cast<OrtSessionOptions*>(options), provider);
}

/**
 * A session for the model file `path` with the first attempt of `provider`
 * (no fallback here: the engine-level ProviderLadder retries the whole engine).
 * `base` holds the session settings without an EP.
 */
inline std::unique_ptr<Ort::Session> CreateOrtSessionWithProvider(Ort::Env& env, const std::string& path,
                                                                  const Ort::SessionOptions& base,
                                                                  std::string_view provider,
                                                                  const char* what) {
  const OrtProviderAttempt attempt = PlanOrtProviderAttempts(provider, {path}).front();
  Ort::SessionOptions options = base.Clone();
  ApplyOrtProviderAttempt(&Ort::GetApi(), static_cast<OrtSessionOptions*>(options), attempt);
#if defined(_WIN32)
  std::wstring wide(path.begin(), path.end());
  auto session = std::make_unique<Ort::Session>(env, wide.c_str(), options);
#else
  auto session = std::make_unique<Ort::Session>(env, path.c_str(), options);
#endif
  LogOrtSessionPlacement(&Ort::GetApi(), static_cast<const OrtSession*>(*session), attempt, what);
  return session;
}
#endif

}  // namespace sherpa_onnx
