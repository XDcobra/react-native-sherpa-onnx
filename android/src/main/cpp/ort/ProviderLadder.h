/**
 * Engine-level execution-provider fallback at init, for every engine (the
 * sherpa-onnx engines and the SDK's own ONNX Runtime sessions).
 *
 * The requested provider becomes a list of steps (PlanOrtProviderAttempts):
 * CoreML -> on iOS 17+ `coreml` with ModelFormat=MLProgram, `coreml` with
 * NeuralNetwork, `cpu`; below iOS 17 `coreml` with NeuralNetwork, `cpu` (a
 * caller's ModelFormat wins); xnnpack / nnapi -> the provider, `cpu`; anything else
 * (cpu, qnn) -> one step. Each step gets a provider string the engine passes
 * on as it is: `coreml:<config file>` (sherpa-onnx's `name:<config file>`
 * route; the SDK's own sessions read the same file) or the plain name.
 *
 * A step counts when the engine builds and, unless it is the last step, one
 * warm-up run with a tiny synthetic input through the feature's own engine
 * path succeeds. A failed step logs ("Failed to enable ... Fallback to ...")
 * and the next one is tried. A CoreML step that failed (create or warm-up)
 * while a later step won leaves a marker in its cache directory; later inits
 * on the same OS version and build skip it ("Skipping ..."). The cache
 * directory is keyed by the model files, the ONNX Runtime version and the
 * options, so a changed model, runtime or option retries; deleting the cache
 * removes the markers. Run-time failures after init leave no marker.
 * The result names the provider that runs; a
 * CoreML step whose cache holds no compiled partition reports `cpu`, because
 * Core ML took no part of the graph.
 */
#pragma once

#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"

namespace sherpa_onnx {

/** One init step: what to try and the provider string to hand to the engine. */
struct ProviderStep {
  OrtProviderAttempt attempt;
  /** `coreml:<config file>`, `cpu`, `xnnpack`, ... */
  std::string engine_provider;
  /** CoreML only: the compiled-model cache directory of this step ("" = none). */
  std::string cache_dir;
};

std::vector<ProviderStep> PlanProviderSteps(std::string_view requested,
                                            const std::vector<std::string>& model_paths);

/** Base name of a provider string, lower case: `coreml:<file>` -> `coreml`, "" -> `cpu`. */
std::string ProviderName(std::string_view provider);

/** True if `provider` is something other than cpu (the engine may fail where cpu would not). */
bool IsAcceleratedProvider(std::string_view provider);

/** CoreML steps: does ONNX Runtime accept the option map (append on scratch options)? */
bool CheckCoreMlStepOptions(const ProviderStep& step, std::string* error);

/** Provider to report for a step that won (CoreML with zero compiled partitions -> cpu). */
std::string ReportedProvider(const ProviderStep& step, const char* what);

void LogProviderStepWon(const ProviderStep& step, const std::string& reported, const char* what);

/** Marker file of a step in its cache directory ("" when the step has none). */
std::string StepFailureMarkerPath(const ProviderStep& step);

/**
 * True when the step failed before on this OS version and build: `reason`
 * gets the recorded failure. A marker from another OS version or build is
 * removed (that step is tried again).
 */
bool ReadStepFailureMarker(const ProviderStep& step, std::string* reason);

/** Records that `step` failed (`phase`: create / warm-up) for later inits. */
void WriteStepFailureMarker(const ProviderStep& step, const std::string& phase,
                            const std::string& error);

void LogProviderStepSkipped(const ProviderStep& step, const OrtProviderAttempt& next,
                            const char* what, const std::string& reason);

struct ProviderLadderResult {
  bool ok = false;
  /** The provider that runs, in the terms of the `provider` option: cpu, coreml, xnnpack, nnapi, qnn. */
  std::string execution_provider;
  /** CoreML steps: `CoreML (ModelFormat=MLProgram)`; else the provider. */
  std::string step;
  /** The last step's error when !ok. */
  std::string error;
  /** One entry per failed or skipped step: `<step> <create|warm-up|skipped>: <error>`. */
  std::vector<std::string> fallbacks;
  /** Steps skipped because of a failure marker. */
  int skipped = 0;
};

namespace ladder_detail {
template <class Fn>
bool Guarded(Fn&& fn, std::string* error) {
  try {
    return fn();
  } catch (const std::exception& e) {
    *error = e.what();
  } catch (...) {
    *error = "unknown C++ exception";
  }
  return false;
}
}  // namespace ladder_detail

/**
 * `build(step, &error) -> bool` creates the engine with `step.engine_provider`
 * (and leaves nothing behind when it fails); `warmup(&error) -> bool` runs the
 * tiny input; `teardown()` destroys what `build` made. All three may throw.
 */
template <class Build, class Warmup, class Teardown>
ProviderLadderResult RunProviderLadder(std::string_view requested,
                                       const std::vector<std::string>& model_paths,
                                       const char* what, Build&& build, Warmup&& warmup,
                                       Teardown&& teardown) {
  ProviderLadderResult r;
  const std::vector<ProviderStep> steps = PlanProviderSteps(requested, model_paths);
  // Failed CoreML steps; recorded only when a later step wins (when every step
  // fails, the cause is not the provider).
  std::vector<std::pair<std::size_t, std::string>> failed;
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const ProviderStep& step = steps[i];
    const bool has_next = i + 1 < steps.size();
    if (has_next && step.attempt.IsCoreMl()) {
      std::string reason;
      if (ReadStepFailureMarker(step, &reason)) {
        LogProviderStepSkipped(step, steps[i + 1].attempt, what, reason);
        r.fallbacks.push_back(step.attempt.Describe() + " skipped: " + reason);
        ++r.skipped;
        continue;
      }
    }
    std::string error;
    std::string phase = "create";
    bool ok = !step.attempt.IsCoreMl() || CheckCoreMlStepOptions(step, &error);
    if (ok) {
      ok = ladder_detail::Guarded([&] { return build(step, &error); }, &error);
      if (!ok && error.empty()) error = "engine creation failed";
    }
    if (ok && has_next) {
      phase = "warm-up";
      ok = ladder_detail::Guarded([&] { return warmup(&error); }, &error);
      if (!ok) {
        if (error.empty()) error = "warm-up run failed";
        std::string ignored;
        ladder_detail::Guarded(
            [&] {
              teardown();
              return true;
            },
            &ignored);
      }
    }
    if (ok) {
      for (const auto& f : failed) {
        const std::size_t colon = f.second.find(": ");
        WriteStepFailureMarker(steps[f.first], f.second.substr(0, colon),
                               colon == std::string::npos ? f.second : f.second.substr(colon + 2));
      }
      r.ok = true;
      r.step = step.attempt.Describe();
      r.execution_provider = ReportedProvider(step, what);
      LogProviderStepWon(step, r.execution_provider, what);
      return r;
    }
    r.error = error;
    r.fallbacks.push_back(step.attempt.Describe() + " " + phase + ": " + error);
    if (!has_next) return r;
    if (step.attempt.IsCoreMl() && !step.cache_dir.empty()) failed.emplace_back(i, phase + ": " + error);
    LogOrtProviderFallback(step.attempt, steps[i + 1].attempt, what,
                           (phase == "warm-up" ? "warm-up run: " + error : error).c_str());
  }
  return r;
}

}  // namespace sherpa_onnx
