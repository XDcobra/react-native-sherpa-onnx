/**
 * Engine-level execution-provider fallback at init, for every engine (the
 * sherpa-onnx engines and the SDK's own ONNX Runtime sessions).
 *
 * The requested provider becomes a list of steps (PlanOrtProviderAttempts):
 * - `coreml`, iOS 17+: ML Program first (`coreml:<temp file>` with only
 *   `ModelFormat=MLProgram`), then plain `coreml` (ONNX Runtime's defaults:
 *   NeuralNetwork), then `cpu`;
 * - `coreml`, below iOS 17 (iOS 15.1 to 16): plain `coreml` (NeuralNetwork),
 *   then `cpu`; Core ML works there, but only with the NeuralNetwork format;
 * - `coreml:<file>`: the one Core ML step (its `ModelFormat` decides the
 *   format); the caller's string goes to the engine unchanged, then `cpu`;
 * - anything else (cpu, xnnpack, nnapi, qnn): one step, as requested.
 * Each step gets a provider string the engine passes on as it is; the SDK's own
 * sessions read it the same way (OrtProviderAttemptFor).
 *
 * A step counts when the engine builds with it. A failed step (the options are
 * rejected or engine creation fails) logs ("Failed to enable ... Fallback to
 * ...") and the next one is tried; out of memory ends the ladder
 * (ProviderLadderResult::out_of_memory); a failure of a later run is the caller's
 * (<MODULE>_PROVIDER_FAILED). Nothing is kept across inits. The result names the
 * provider of the step that won.
 */
#pragma once

#include <exception>
#include <string>
#include <string_view>
#include <vector>

#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/NativeRunGuard.h"

namespace sherpa_onnx {

/** One init step: what to try and the provider string to hand to the engine. */
struct ProviderStep {
  OrtProviderAttempt attempt;
  /** `coreml:<config file>`, `coreml`, `cpu`, `xnnpack`, ... */
  std::string engine_provider;
};

std::vector<ProviderStep> PlanProviderSteps(std::string_view requested);

/** Base name of a provider string, lower case: `coreml:<file>` -> `coreml`, "" -> `cpu`. */
std::string ProviderName(std::string_view provider);

/** True if `provider` is something other than cpu (the engine may fail where cpu would not). */
bool IsAcceleratedProvider(std::string_view provider);

/** CoreML steps: does ONNX Runtime accept the option map (append on scratch options)? */
bool CheckCoreMlStepOptions(const ProviderStep& step, std::string* error);

void LogProviderStepWon(const ProviderStep& step, const char* what);

struct ProviderLadderResult {
  bool ok = false;
  /** The provider that runs, in the terms of the `provider` option: cpu, coreml, xnnpack, nnapi, qnn. */
  std::string execution_provider;
  /** CoreML steps: `CoreML (ModelFormat=MLProgram)`; else the provider. */
  std::string step;
  /** The last step's error when !ok. */
  std::string error;
  /** One entry per failed step: `<step> create: <error>`. */
  std::vector<std::string> fallbacks;
  /**
   * A step ran out of memory (std::bad_alloc or an allocation-failure text).
   * Out of memory ends the ladder: no later step is tried, and the caller
   * reports its module's <MODULE>_OUT_OF_MEMORY code with `error`.
   */
  bool out_of_memory = false;
};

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
}  // namespace ladder_detail

/**
 * `build(step, &error) -> bool` creates the engine with `step.engine_provider`
 * and leaves nothing behind when it fails (a half-built engine is released
 * before it returns false or throws). It may throw.
 */
template <class Build>
ProviderLadderResult RunProviderLadder(std::string_view requested, const char* what,
                                       Build&& build) {
  ProviderLadderResult r;
  const std::vector<ProviderStep> steps = PlanProviderSteps(requested);
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const ProviderStep& step = steps[i];
    std::string error;
    bool out_of_memory = false;
    bool ok = !step.attempt.IsCoreMl() || CheckCoreMlStepOptions(step, &error);
    if (ok) {
      ok = ladder_detail::Guarded([&] { return build(step, &error); }, &error, &out_of_memory);
      if (!ok && error.empty()) error = out_of_memory ? "out of memory" : "engine creation failed";
    }
    if (out_of_memory) {
      r.error = error;
      r.out_of_memory = true;
      return r;
    }
    if (ok) {
      r.ok = true;
      r.step = step.attempt.Describe();
      r.execution_provider = ProviderName(step.attempt.provider);
      LogProviderStepWon(step, what);
      return r;
    }
    r.error = error;
    r.fallbacks.push_back(step.attempt.Describe() + " create: " + error);
    if (i + 1 == steps.size()) return r;
    LogOrtProviderFallback(step.attempt, steps[i + 1].attempt, what, error.c_str());
  }
  return r;
}

}  // namespace sherpa_onnx
