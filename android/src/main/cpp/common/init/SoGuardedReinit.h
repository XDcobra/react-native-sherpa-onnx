/**
 * SoGuardedReinit.h
 *
 * The registry re-init (and the destroy) with every C++ exception turned into a SoInitError, for the bridges whose
 * entry point must never let one escape (JNI: an exception that unwinds out of a native method
 * aborts the process). `reinit` rethrows what the load throws (the slot is usable again by then),
 * `make_shared<Engine>()` can throw bad_alloc, and `release()` / the quiesce can throw: all of it
 * lands here. bad_alloc (and an allocation failure text) -> kOutOfMemory, any other exception ->
 * kLoad. Header-only, no JNI types, so a host test can drive it with a throwing engine.
 */

#ifndef SHERPA_ONNX_SO_GUARDED_REINIT_H
#define SHERPA_ONNX_SO_GUARDED_REINIT_H

#include "../SoReleaseNoThrow.h"
#include "../../ort/NativeRunGuard.h"
#include "init/SoEngineRegistry.h"
#include "init/SoInitError.h"

#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

/** The init error of a guarded native failure: out of memory, else a load failure. */
inline SoInitError SoInitErrorOfFailure(NativeRunFailure&& failure) noexcept {
  // No string construction from text in the OOM path. Both default construction of
  // the key and moving the already guarded message are non-throwing in C++17.
  const auto kind = failure.outOfMemory ? SoInitErrorKind::kOutOfMemory : SoInitErrorKind::kLoad;
  static_assert(noexcept(SoInitError{kind, {}, std::move(failure.message)}));
  return {kind, {}, std::move(failure.message)};
}

/**
 * `registry.reinit(id, load, quiesce)` as a SoInitError: the module's registry error for the
 * status (`loadError()` is what a failed load reported), or the error of an exception.
 */
template <class Engine, class Load, class Quiesce, class LoadError>
SoInitError SoReinitGuarded(SoEngineRegistry<Engine>& registry, const char* module, const std::string& id,
                            Load&& load, Quiesce&& quiesce, LoadError&& loadError) noexcept {
  NativeRunFailure failure;
  SoInitError error;
  // Guard the status and load error conversion too. Even formatting the message can allocate.
  if (!GuardNativeRunReport(module, &failure, [&] {
        const auto status = registry.reinit(id, std::forward<Load>(load), std::forward<Quiesce>(quiesce));
        if (status != SoRegistryStatus::kOk) {
          error = SoRegistryError(status, module, id,
                                  status == SoRegistryStatus::kLoadFailed ? SoInitError(loadError()) : SoInitError());
        }
      }, " init")) {
    return SoInitErrorOfFailure(std::move(failure));
  }
  return error;
}

/**
 * `registry.remove(id, quiesce)` with every C++ exception caught: true with `*status`, or false
 * with `*failure` (a release or the quiesce threw). The bridge turns a failure into its
 * `<MOD>_OUT_OF_MEMORY` or `<MOD>_DESTROY_FAILED`.
 */
template <class Engine, class Quiesce>
bool SoRemoveGuarded(SoEngineRegistry<Engine>& registry, const std::string& id, Quiesce&& quiesce,
                     SoRegistryStatus* status, NativeRunFailure* failure) noexcept {
  return GuardNativeRunReport("destroy", failure, [&] { *status = registry.remove(id, std::forward<Quiesce>(quiesce)); });
}

struct SoShutdownResult {
  size_t removed = 0;
  std::optional<NativeRunFailure> failure;
};

/** Shut down each (name, registry) pair independently, logging every failure in order. */
template <class Engine, class... Rest>
SoShutdownResult SoRemoveAllGuarded(const char* name, SoEngineRegistry<Engine>& registry, Rest&... rest) noexcept {
  SoShutdownResult result;
  NativeRunFailure failure;
  if (!GuardNativeRunReport("shutdown", &failure, [&] { registry.removeAll(result.removed); })) {
    SoLogCleanupFailure(name, failure.message.c_str());
    result.failure = std::move(failure);
  }
  if constexpr (sizeof...(rest) != 0) {
    auto next = SoRemoveAllGuarded(rest...);
    result.removed += next.removed;
    if (!result.failure) result.failure = std::move(next.failure);
  }
  return result;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_GUARDED_REINIT_H
