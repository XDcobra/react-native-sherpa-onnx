/**
 * Execution providers for the SDK's own ONNX Runtime sessions (OCR,
 * alignment, pyannote, sortformer), in sherpa-onnx's fallback style: an EP
 * that is missing or cannot be appended logs and stays on cpu. The init steps
 * of a requested provider (PlanOrtProviderAttempts) are the same for both
 * layers; each step's provider string means the same to a sherpa-onnx engine
 * and to an SDK session (OrtProviderAttemptFor).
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
  /** CoreML only: the caller's `coreml:<file>` this attempt is ("" = the SDK's step). */
  std::string config_file;

  bool IsCoreMl() const { return provider == "coreml"; }
  /** For logs: `CoreML (ModelFormat=MLProgram)`, `cpu`, ... */
  std::string Describe() const;
};

/**
 * The init steps for a requested `provider`:
 * - `coreml`, iOS 17+: ML Program first (`ModelFormat=MLProgram`), then ONNX
 *   Runtime's defaults (NeuralNetwork), then cpu.
 * - `coreml`, below iOS 17 (the SDK supports iOS 15.1+): NeuralNetwork (ONNX
 *   Runtime's defaults), then cpu. Core ML works there, but only with the
 *   NeuralNetwork format: on iOS 16 it can abort the process while it loads an
 *   ML Program, which no fallback catches.
 * - `coreml:<file>`: the caller's file is the one Core ML step on every iOS
 *   version, used as it is (its `ModelFormat` decides the format; without
 *   one, NeuralNetwork), then cpu. A file that cannot be read: cpu.
 *   `MLComputeUnits` values: see `ExecutionProvider` in src/provider.ts.
 * - every other provider (cpu, xnnpack, nnapi, qnn, ...): one step, as
 *   requested; a create failure fails the init.
 * A provider ONNX Runtime does not list, or a name no engine knows: cpu.
 */
std::vector<OrtProviderAttempt> PlanOrtProviderAttempts(std::string_view provider);

/**
 * The one attempt an engine provider string names (a step's provider string,
 * or a provider passed without the init fallback): `coreml` = ONNX Runtime's
 * defaults, `coreml:<file>` = the file's keys. What ONNX Runtime lacks: cpu.
 */
OrtProviderAttempt OrtProviderAttemptFor(std::string_view engine_provider);

/** Appends the attempt's EP to `options`. Never throws; a failure logs and leaves cpu. */
void ApplyOrtProviderAttempt(const OrtApi* api, OrtSessionOptions* options,
                             const OrtProviderAttempt& attempt);

/** Appends the EP `provider` names (OrtProviderAttemptFor). `api` / `options` null is a no-op. */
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
 * A session for the model file `path` with the attempt `provider` names (no
 * fallback here: the engine-level ProviderLadder retries the whole engine).
 * `base` holds the session settings without an EP.
 */
inline std::unique_ptr<Ort::Session> CreateOrtSessionWithProvider(Ort::Env& env, const std::string& path,
                                                                  const Ort::SessionOptions& base,
                                                                  std::string_view provider,
                                                                  const char* what) {
  const OrtProviderAttempt attempt = OrtProviderAttemptFor(provider);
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
