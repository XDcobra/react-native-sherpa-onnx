/**
 * Engine-level execution-provider attempts at init, for every engine (the
 * sherpa-onnx engines and the SDK's own ONNX Runtime sessions).
 *
 * The caller's request is a list (`ProviderRequest`; a string is a list of one).
 * Native code gets it encoded, the entries joined by '\n' (SplitProviderRequest).
 * Each entry is exactly ONE attempt, tried in order, and nothing is added: no
 * implicit cpu step, no expansion by OS version, no silent remap. An entry is
 * `<name>` or `<name>:<config file>` (ort/CoreMlConfig.h, one parser).
 *
 * Before an attempt is built, the pre-check (PrecheckProvider) looks at
 * - the name (an unknown one is `unavailable` / `unknown_provider`),
 * - the platform (`platform`: coreml needs Apple, nnapi needs Android),
 * - the OS version (`os_version`: nnapi below Android API 27, coreml below
 *   iOS 15.1),
 * - the execution providers ONNX Runtime lists (`not_compiled`),
 * - the config file and a scratch append of the keys on throw-away session
 *   options (`options_rejected`; for `qnn` in a sherpa-onnx engine: only the key
 *   `htp_perf_mode`),
 * - the model files (EngineTraits::model): files that only one provider can build
 *   (QNN context binaries) with another provider, `qnn` on ONNX files, and QNN
 *   context binaries for another SoC than the device's (`model_mismatch`); the QNN
 *   runtime libraries missing on a device whose SoC could run them (`runtime_missing`).
 * An attempt that passes is built (`build`, guarded): created, or `failed` /
 * `create_failed`. Out of memory ends the list (`failed` / `out_of_memory`,
 * ProviderLadderResult::out_of_memory).
 *
 * The result names every attempt (provider as passed, outcome, reason, message,
 * duration) and the provider that runs. When no attempt is created the result says
 * how the module reports it: `<MODULE>_OUT_OF_MEMORY`, `<MODULE>_PROVIDER_FAILED`
 * (phase `init`, the last attempt was not cpu) or `<MODULE>_INIT_FAILED` (the last
 * attempt was cpu). A failure of a later run is the caller's
 * (<MODULE>_PROVIDER_FAILED, phase `run`). Nothing is kept across inits.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/NativeRunGuard.h"

namespace sherpa_onnx {

/** Which layer builds the engine: sherpa-onnx's own session code or the SDK's ONNX Runtime sessions. */
enum class EngineKind { kSherpa, kOwnSession };

/** What the QNN System API says about the context binaries an engine is about to load. */
struct QnnTargetFacts {
  /** `ok`, or why there is no SoC: library_missing, symbol_missing, no_provider (the runtime),
   *  unreadable_file, info_failed, soc_not_in_binary_info, mixed_soc (the files). */
  std::string status;
  std::string detail;
  /** The SoC of the SDK's table the binaries target ("" when the id is outside the table). */
  std::string soc;
  /** The raw Qnn_SocModel_t id, 0 when unknown. */
  uint32_t soc_id = 0;
};

/**
 * Facts of the model files an attempt loads, read from the files, never from names: the only
 * provider that can build them, and (for QNN context binaries) what the QNN System API says about
 * exactly these binaries. Empty for ONNX files (any provider) and for the SDK's own sessions.
 */
struct ModelFacts {
  /** "qnn" for QNN context binaries; "" for ONNX files. */
  std::string required_provider;
  /** For required_provider "qnn": reads the binaries' target, at most once, only when the pre-check needs it. */
  std::function<QnnTargetFacts()> qnn_target;
};

/**
 * What the pre-check needs to know about the engine an attempt builds: its kind,
 * whether sherpa-onnx has a QNN implementation for it (offline and online speech
 * recognition, for some model kinds), and the facts of its model files. These are
 * facts of the linked code and the files, not policy.
 */
struct EngineTraits {
  // NOLINTNEXTLINE(google-explicit-constructor): every engine names its kind.
  EngineTraits(EngineKind k) : kind(k) {}
  EngineTraits(EngineKind k, bool sherpa_qnn_path) : kind(k), qnn(sherpa_qnn_path) {}
  EngineTraits(EngineKind k, bool sherpa_qnn_path, ModelFacts files)
      : kind(k), qnn(sherpa_qnn_path), model(std::move(files)) {}
  EngineKind kind;
  /** sherpa-onnx builds this engine with `provider == "qnn"` (without it sherpa-onnx exits or runs cpu). */
  bool qnn = false;
  ModelFacts model;
};

inline constexpr std::size_t kMaxProviderMessage = 400;

/** One tried attempt, as the JS `ProviderAttempt`. */
struct ProviderAttemptInfo {
  /** The entry as the caller passed it, including `:<file>`. */
  std::string provider;
  /**
   * The model the attempt built, for an engine made of several models (offline
   * diarization: `segmentation`, `embedding`); "" for an engine with one model.
   */
  std::string model;
  /** `created`, `unavailable`, `failed`. */
  std::string outcome;
  /** `unknown_provider`, `platform`, `not_compiled`, `runtime_missing`, `os_version`, `options_rejected`, `model_mismatch`, `create_failed`, `out_of_memory`; "" when created. */
  std::string reason;
  /** One line, at most kMaxProviderMessage bytes; "" when none. */
  std::string message;
  int64_t duration_ms = 0;
};

/** One init attempt: what to build and the provider string to hand to the engine. */
struct ProviderStep {
  OrtProviderAttempt attempt;
  /** What the engine takes: `coreml`, `coreml:<file>`, `cpu`, `xnnpack`, ... */
  std::string engine_provider;
};

/**
 * Out of memory inside a call that swallows it. sherpa-onnx's C API catches every
 * std::exception in its `SherpaOnnxCreate*` functions (std::bad_alloc included) and
 * returns null, so a real allocation failure there looks like any failed create.
 * The SDK installs a chained std::new_handler once when it loads: it records the
 * failure in a thread-local flag and then does what the previous handler did (or
 * throws std::bad_alloc when there was none), so operator new behaves as before.
 * The attempt list clears the flag before each build and reads it after a failed
 * one: set means out of memory. Allocations that bypass operator new (malloc, such
 * as ONNX Runtime's arena) are not seen and stay `create_failed`.
 */
void InstallAllocationFailureHandler();
/** True if an operator new on this thread failed since the last call; clears the flag. */
bool TakeAllocationFailure();

/** Base name of a provider string, lower case: `coreml:<file>` -> `coreml`, "" -> `cpu`. */
std::string ProviderName(std::string_view provider);

/** True if `provider` is something other than cpu (the engine may fail where cpu would not). */
bool IsAcceleratedProvider(std::string_view provider);

/**
 * `text` as valid UTF-8: every invalid or truncated sequence becomes U+FFFD. Paths and
 * ONNX Runtime messages in a report are bytes; the bridges' JSON parsers (iOS
 * NSJSONSerialization, JNI strings) need valid UTF-8.
 */
std::string ValidUtf8(std::string_view text);

/** One line of at most `max` bytes (cut at a character boundary). */
std::string OneLineMessage(const std::string& text, std::size_t max = kMaxProviderMessage);

struct PrecheckResult {
  bool ok = true;
  /** When !ok: `unavailable` or `failed`. */
  std::string outcome;
  std::string reason;
  std::string message;
};

/** The pre-check of one entry (see the file comment). Reads CurrentHostFacts(). */
PrecheckResult PrecheckProvider(const ProviderSpec& spec, const EngineTraits& engine);

/** The provider-file key of `qnn:<file>` for sherpa-onnx's QNN path (QnnConfig::htp_perf_mode). */
inline constexpr const char* kQnnHtpPerfModeKey = "htp_perf_mode";

/** What a `qnn:<file>` sets on sherpa-onnx's QNN path. Plain `qnn`: the defaults. */
struct QnnEngineOptions {
  /** Pin the HTP to its maximum clocks while the engine lives (QnnConfig::htp_perf_mode). */
  bool htp_perf_mode = false;
};

/**
 * The one parser of the keys of a `qnn:<file>` for the sherpa-onnx engines: `htp_perf_mode` with
 * `0`, `1`, `true` or `false`. Any other key, and every session key, is an error: sherpa-onnx's
 * QNN path reads no other key (ONNX Runtime's QNN execution provider option
 * `htp_performance_mode` is another thing, for the SDK's ORT probe). The pre-check rejects such a
 * file (`options_rejected`); the build takes the value per attempt.
 */
bool ParseQnnEngineOptions(const OrtOptionMap& ep_options, const OrtOptionMap& session_keys,
                           QnnEngineOptions* out, std::string* error);

/** The QNN options of a step (its `qnn:<file>`); the defaults when it has none or they do not parse. */
QnnEngineOptions QnnEngineOptionsOf(const ProviderStep& step);

/** The step for an entry that passed the pre-check. */
ProviderStep MakeProviderStep(const ProviderSpec& spec, const EngineTraits& engine);

void LogProviderStepWon(const ProviderStep& step, const char* what);

struct ProviderLadderResult {
  bool ok = false;
  /** The provider that runs, in the terms of the `provider` option: cpu, coreml, xnnpack, nnapi, qnn. */
  std::string execution_provider;
  /** CoreML: `CoreML (ModelFormat=NeuralNetwork)`; else the provider. */
  std::string step;
  /** When !ok: the last attempt's message, `<provider>: <message>`. */
  std::string error;
  /** Every attempt in order (at least one). */
  std::vector<ProviderAttemptInfo> attempts;
  /**
   * A attempt ran out of memory (a typed std::bad_alloc or a process allocation
   * failure text, sherpaonnx::IsOutOfMemory). Out of memory ends the list: no later
   * attempt is tried, and the caller reports its module's <MODULE>_OUT_OF_MEMORY
   * code with `error`. An accelerator's device-memory error is no out of memory.
   */
  bool out_of_memory = false;
  /** !ok and not out of memory: every attempt failed and the last one was not cpu. */
  bool provider_failed = false;
  /** !ok: the last attempt's provider name (bare). */
  std::string last_provider;

  /** `[{"provider":...,"model":...,"outcome":...,"reason":...,"message":...,"durationMs":N}, ...]` */
  std::string AttemptsJson() const;
  /**
   * What a module reports to JS, as one JSON object:
   * `{"kind":"ok|provider_failed|init_failed|out_of_memory","provider":<last bare name>,"attempts":[...]}`.
   * `provider_failed` -> `<MODULE>_PROVIDER_FAILED` with phase `init`,
   * `init_failed` -> `<MODULE>_INIT_FAILED`, `out_of_memory` -> `<MODULE>_OUT_OF_MEMORY`.
   */
  std::string ReportJson() const;
};

/**
 * The result of an engine built from several models, each with its own attempt list,
 * in the order they ran: the attempts of all of them, each tagged with its model's
 * role. It is created when every model is; `execution_provider` is then the first
 * model's provider other than cpu, else cpu. When a model failed (the last part), the
 * failure fields (`error`, `out_of_memory`, `provider_failed`, `last_provider`) are
 * that model's.
 */
ProviderLadderResult CombineModelResults(
    const std::vector<std::pair<std::string, ProviderLadderResult>>& parts);

namespace ladder_detail {
template <class Fn>
bool Guarded(Fn&& fn, std::string* error, bool* out_of_memory) {
  try {
    return fn();
  } catch (const std::exception& e) {
    *out_of_memory = sherpaonnx::IsOutOfMemory(e);
    try {
      *error = e.what();
    } catch (...) {
    }
  } catch (...) {
    *error = "unknown C++ exception";
  }
  return false;
}

inline int64_t MillisSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
      .count();
}

void LogAttempt(const ProviderAttemptInfo& a, const char* what);
}  // namespace ladder_detail

/**
 * `requested` is the encoded request (entries joined by '\n'; one entry for a
 * string). `build(step, &error) -> bool` creates the engine with
 * `step.engine_provider` and leaves nothing behind when it fails (a half-built
 * engine is released before it returns false or throws). It may throw; it must
 * signal out of memory by throwing (std::bad_alloc, sherpaonnx::NativeBadAlloc),
 * never by returning false. `engine` says whose session code builds the engine.
 */
template <class Build>
ProviderLadderResult RunProviderLadderImpl(std::string_view requested, const char* what,
                                           Build&& build, const EngineTraits& engine) {
  ProviderLadderResult r;
  const std::vector<std::string> entries = SplitProviderRequest(requested);
  for (const std::string& entry : entries) {
    const auto t0 = std::chrono::steady_clock::now();
    ProviderAttemptInfo info;
    info.provider = entry;
    ProviderSpec spec;
    PrecheckResult pre;
    ProviderStep step;
    std::string error;
    bool out_of_memory = false;
    // The parse, the pre-check and the step allocate: they run guarded like the build.
    const bool prepared = ladder_detail::Guarded(
        [&] {
          spec = ParseProviderSpec(entry);
          info.provider = spec.raw;
          r.last_provider = spec.name;
          pre = PrecheckProvider(spec, engine);
          if (pre.ok) step = MakeProviderStep(spec, engine);
          return true;
        },
        &error, &out_of_memory);
    if (prepared && !pre.ok) {
      info.outcome = pre.outcome;
      info.reason = pre.reason;
      info.message = OneLineMessage(pre.message);
      info.duration_ms = ladder_detail::MillisSince(t0);
      r.error = spec.name + ": " + pre.message;
      ladder_detail::LogAttempt(info, what);
      r.attempts.push_back(std::move(info));
      continue;
    }
    (void)TakeAllocationFailure();
    const bool ok = prepared && ladder_detail::Guarded([&] { return build(step, &error); }, &error,
                                                        &out_of_memory);
    // A failed create whose allocation failure was swallowed (sherpa-onnx's C API).
    if (TakeAllocationFailure() && !ok && !out_of_memory) {
      out_of_memory = true;
      error = "out of memory (an allocation failed while the engine was created)" +
              (error.empty() ? std::string() : ": " + error);
    }
    info.duration_ms = ladder_detail::MillisSince(t0);
    if (ok) {
      info.outcome = "created";
      ladder_detail::LogAttempt(info, what);
      r.attempts.push_back(std::move(info));
      r.ok = true;
      r.step = step.attempt.Describe();
      r.execution_provider = spec.name;
      r.error.clear();
      r.provider_failed = false;
      LogProviderStepWon(step, what);
      return r;
    }
    if (error.empty()) error = out_of_memory ? "out of memory" : "engine creation failed";
    info.outcome = "failed";
    info.reason = out_of_memory ? "out_of_memory" : "create_failed";
    info.message = OneLineMessage(error);
    r.error = error;
    ladder_detail::LogAttempt(info, what);
    r.attempts.push_back(std::move(info));
    if (out_of_memory) {
      r.out_of_memory = true;
      return r;
    }
  }
  r.provider_failed = !r.ok && r.last_provider != "cpu";
  return r;
}

/**
 * The init attempt list of an engine (see the file comment). `engine` has no default:
 * every caller says whose session code builds the engine, because the pre-check
 * (kind-specific only for qnn) and the provider string handed to the build differ. The
 * engine keeps the result's ReportJson() with its init result (and with the engine in
 * a shared cache), and the bridge reads it from there: nothing is kept per thread.
 */
template <class Build>
ProviderLadderResult RunProviderLadder(std::string_view requested, const char* what, Build&& build,
                                       const EngineTraits& engine) {
  return RunProviderLadderImpl(requested, what, std::forward<Build>(build), engine);
}

}  // namespace sherpa_onnx
