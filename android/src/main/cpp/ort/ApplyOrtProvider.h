/**
 * Execution providers for the SDK's own ONNX Runtime sessions (OCR,
 * alignment, pyannote, sortformer). One request entry (`<name>` or
 * `<name>:<file>`, ort/CoreMlConfig.h) becomes one OrtProviderAttempt
 * (OrtProviderAttemptFor), and the same entry means the same to a sherpa-onnx
 * engine. The init attempt list lives in ort/ProviderLadder.h: it checks each
 * attempt before it is built (CheckOrtProviderOptions) and reports what it
 * tried. ApplyOrtProviderAttempt throws when the EP cannot be appended, so a
 * session never runs on cpu while the attempt names another provider; only
 * ApplyOrtProvider (no attempt list around it) logs and stays on cpu.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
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

/** One execution-provider configuration for a session. */
struct OrtProviderAttempt {
  /** Lower case: `cpu`, `xnnpack`, `nnapi`, `coreml`, `qnn`, or the caller's other name. */
  std::string provider;
  /** The provider keys of the caller's `<name>:<file>`. */
  OrtOptionMap ep_options;
  /** Session keys of the caller's file (LogSeverityLevel, SessionConfig.<key>, ...). */
  OrtOptionMap session_keys;
  /** The caller's `<name>:<file>` ("" without one). */
  std::string config_file;

  bool IsCoreMl() const { return provider == "coreml"; }
  /** For logs: `CoreML (ModelFormat=NeuralNetwork)`, `cpu`, ... */
  std::string Describe() const;
};

/** ONNX Runtime's name of the EP a provider name stands for ("" = none known). */
const char* OrtEpNameOf(const std::string& provider);

OrtProviderAttempt OrtProviderAttemptFromSpec(const ProviderSpec& spec);

/**
 * The one attempt an engine provider string names. `cpu` for an empty string.
 * An unknown name stays as it is (ApplyOrtProviderAttempt logs and stays on cpu).
 */
OrtProviderAttempt OrtProviderAttemptFor(std::string_view engine_provider);

/**
 * Appends the attempt's EP to `options` (nothing for cpu). false with `*error`
 * when the EP is not available here or ONNX Runtime rejects the keys. Does not
 * touch the caller's session keys.
 */
bool AppendOrtProvider(const OrtApi* api, OrtSessionOptions* options,
                       const OrtProviderAttempt& attempt, std::string* error);

/**
 * The NNAPI flags bit set of an `nnapi:<file>`'s keys, as sherpa-onnx reads them: the four
 * NNAPI_FLAG_* keys with the values 0, 1, true or false. false with `*error` (an
 * `options_rejected`) for another key, another value, or NNAPI_FLAG_CPU_DISABLED together with
 * NNAPI_FLAG_CPU_ONLY. `*flags` is set only on success.
 */
bool ParseNnapiFlags(const OrtOptionMap& keys, uint32_t* flags, std::string* error);

/**
 * The EP keys of an `xnnpack:<file>`, as sherpa-onnx's BuildXnnpackProviderOptions reads them:
 * only intra_op_num_threads, with 1 to 9 digits; session keys (and DEBUG) are skipped. false with
 * `*error` (an `options_rejected`) for another key or value. `*out` is set only on success.
 */
bool ParseXnnpackOptions(const OrtOptionMap& keys, OrtOptionMap* out, std::string* error);

/**
 * Pre-check: a scratch append of the attempt's EP and keys on throw-away session
 * options, so a rejected option is known before an engine is built. true when it
 * is accepted (or cannot be checked here), false with `*error` when ONNX Runtime
 * rejects it.
 */
bool CheckOrtProviderOptions(const OrtProviderAttempt& attempt, std::string* error);

/**
 * Appends the attempt's EP and session keys to `options`. Throws std::runtime_error
 * when the EP cannot be appended (the init ladder reports it as a failed attempt).
 */
void ApplyOrtProviderAttempt(const OrtApi* api, OrtSessionOptions* options,
                             const OrtProviderAttempt& attempt);

/**
 * Tests: `observer` sees every attempt ApplyOrtProviderAttempt applies to a session's
 * options (before the EP is appended), so a host test of an engine's real load path can
 * check which provider and keys reached its session. Empty clears it.
 */
void SetOrtProviderApplyObserverForTesting(std::function<void(const OrtProviderAttempt&)> observer);

/** Appends the EP `provider` names (OrtProviderAttemptFor). `api` / `options` null is a no-op. */
void ApplyOrtProvider(const OrtApi* api, OrtSessionOptions* options, std::string_view provider);

/** Operator type -> number of nodes of that type (ONNX Runtime's EpAssignedNode_GetOperatorType). */
using OrtOpCounts = std::map<std::string, size_t>;

/** How ONNX Runtime split a session's nodes between the attempt's EP and the others. */
struct OrtSessionPlacement {
  /** false: not reported (cpu, an EP without a known name, or an ONNX Runtime without the API). */
  bool known = false;
  /** Subgraphs the attempt's EP took. */
  size_t partitions = 0;
  /** Nodes in them. */
  size_t ep_nodes = 0;
  /** Nodes the session has in all (every EP's subgraphs, cpu's included). */
  size_t total_nodes = 0;
  /**
   * The EP's single-node (static kernel) assignments are not in the assignment info, so
   * `ep_nodes` only holds what ONNX Runtime recorded under it (fused groups) and is not the
   * placement. ONNX Runtime records a subgraph only when it assigns it itself; an EP that prefers
   * the NHWC layout and runs static kernels (XNNPACK) gets those nodes assigned during the layout
   * pass, before that step, so they never appear. The layout pass also inserts Transpose nodes that
   * run on cpu and are recorded. Use DerivePlacementWithBaseline to read the placement from a cpu
   * session of the same model.
   */
  bool ep_omitted = false;
  /** With `ep_omitted`: the operator types of the nodes recorded under every other EP. */
  OrtOpCounts other_ops;
};

/** True for a provider whose own nodes ONNX Runtime does not record (see OrtSessionPlacement::ep_omitted). */
bool EpOmitsAssignedNodes(const std::string& provider);

/**
 * Operator types of all nodes a session recorded (`session.record_ep_graph_assignment_info` must be
 * "1"): for a cpu-only session every node of the graph after the EP-independent optimizations.
 * Empty when unknown (an ONNX Runtime without the API, or the entry not set).
 */
OrtOpCounts GetOrtSessionOpCounts(const OrtApi* api, const OrtSession* session);

/** Sum of the counts. */
size_t SumOpCounts(const OrtOpCounts& counts);

/**
 * Nodes in all subgraphs a session recorded; the sum of GetOrtSessionOpCounts. 0 when unknown.
 */
size_t GetOrtSessionAssignedNodes(const OrtApi* api, const OrtSession* session);

/**
 * The placement of an EP that is `ep_omitted`, derived per operator type from a cpu session of the
 * same model: for each type the baseline has more nodes of than the provider session recorded under
 * other EPs, the surplus is the provider's (static kernels, fused groups and QDQ groups recorded
 * under it alike). Transposes the layout pass inserted are recorded on cpu but absent from the
 * baseline, so they never subtract anything. Limit: a model Transpose the layout optimizer cancels
 * leaves one node of false credit. `known` false when the baseline is empty. A placement that is
 * not `ep_omitted` is returned as it is.
 */
OrtSessionPlacement DerivePlacementWithBaseline(OrtSessionPlacement recorded, const OrtOpCounts& baseline);

/**
 * The placement of the session's nodes (the session needs `session.record_ep_graph_assignment_info`,
 * which AppendOrtProvider sets). The shared provider probe (ort/ProviderProbe.h) asks whether the
 * EP took a node. `known` false for cpu.
 */
OrtSessionPlacement GetOrtSessionPlacement(const OrtApi* api, const OrtSession* session,
                                           const OrtProviderAttempt& attempt);

/**
 * The shared provider probe only: appends the QNN EP by name with the attempt's keys (what the
 * former Java probe did with an empty option map) and records the placement. The SDK's engine
 * sessions never append QNN (AppendOrtProvider refuses it). Applies the attempt's session keys.
 * The caller holds NativeEnvReadLock across the append and session creation.
 */
bool AppendQnnForProbe(const OrtApi* api, OrtSessionOptions* options, const OrtProviderAttempt& attempt,
                       std::string* error);

/**
 * Logs how ONNX Runtime placed the session's nodes ("<EP> <what>: <format>
 * partitions=P nodes=M of N"), the GetCapability summary that ONNX Runtime itself
 * logs only at INFO / WARNING. Logging only: it is not part of the API. Returns
 * P, or -1 when unknown / cpu.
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
