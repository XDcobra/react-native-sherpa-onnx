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

#include "../../ort/NativeRunGuard.h"
#include "init/SoEngineRegistry.h"
#include "init/SoInitError.h"

#include <string>
#include <utility>

namespace sherpaonnx {

/** The init error of a guarded native failure: out of memory, else a load failure. */
inline SoInitError SoInitErrorOfFailure(const NativeRunFailure& failure) {
  return SoInitError::Of(failure.outOfMemory ? SoInitErrorKind::kOutOfMemory : SoInitErrorKind::kLoad, "",
                         failure.message);
}

/**
 * `registry.reinit(id, load, quiesce)` as a SoInitError: the module's registry error for the
 * status (`loadError()` is what a failed load reported), or the error of an exception.
 */
template <class Engine, class Load, class Quiesce, class LoadError>
SoInitError SoReinitGuarded(SoEngineRegistry<Engine>& registry, const std::string& module, const std::string& id,
                            Load&& load, Quiesce&& quiesce, LoadError&& loadError) {
  SoRegistryStatus status = SoRegistryStatus::kOk;
  NativeRunFailure failure;
  if (!GuardNativeRunReport((module + " init").c_str(), &failure, [&] {
        status = registry.reinit(id, std::forward<Load>(load), std::forward<Quiesce>(quiesce));
      })) {
    return SoInitErrorOfFailure(failure);
  }
  SoInitError error;
  try {
    // Only a failed load has a module error to report; nothing may throw past the boundary.
    error = SoRegistryError(status, module, id,
                            status == SoRegistryStatus::kLoadFailed ? SoInitError(loadError()) : SoInitError());
  } catch (...) {
    error = SoInitError::Of(SoInitErrorKind::kLoad, "", module + " engine load failed");
  }
  return error;
}

/**
 * `registry.remove(id, quiesce)` with every C++ exception caught: true with `*status`, or false
 * with `*failure` (a release or the quiesce threw). The bridge turns a failure into its
 * `<MOD>_DESTROY_FAILED`.
 */
template <class Engine, class Quiesce>
bool SoRemoveGuarded(SoEngineRegistry<Engine>& registry, const std::string& id, Quiesce&& quiesce,
                     SoRegistryStatus* status, NativeRunFailure* failure) {
  return GuardNativeRunReport("destroy", failure, [&] { *status = registry.remove(id, std::forward<Quiesce>(quiesce)); });
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_GUARDED_REINIT_H
