/**
 * SoInitError.h
 *
 * The structured failure of an engine init or an instance lookup, and the one row per module
 * that turns it into the module's public code. The shared C++ (Resolve*Init, the engine
 * registry, the load) says *what* failed; the bridges (Kotlin, ObjC++) reject with
 * `codes.codeFor(error.kind)` and never write a code literal of their own. Header-only.
 *
 * Kind -> code (the same for every module):
 *   kInvalidOption -> <MOD>_INVALID_ARGUMENT   a blank instance id, a wrongly typed / non-finite /
 *                                              non-whole / negative option, a missing or unknown
 *                                              initMode, modelDir, modelType or modelPaths
 *   kModel, kDetect, kLoad -> <MOD>_INIT_FAILED  the model files (missing path, detection, load)
 *   kOutOfMemory   -> <MOD>_OUT_OF_MEMORY
 *   kProvider      -> <MOD>_PROVIDER_FAILED    every provider attempt failed, the last not cpu
 *   kBusy          -> <MOD>_INSTANCE_BUSY      init only: another init of the id runs, or a use of
 *                                              the engine did not end within the drain wait of a
 *                                              re-init (a destroy never answers it)
 *   kInstance      -> <MOD>_INSTANCE_NOT_FOUND  no usable engine for this id: never initialized,
 *                                              destroyed, or its re-init failed
 */

#ifndef SHERPA_ONNX_SO_INIT_ERROR_H
#define SHERPA_ONNX_SO_INIT_ERROR_H

#include "init/SoInitScalars.h"

#include <string>
#include <utility>

namespace sherpaonnx {

enum class SoInitErrorKind {
  kNone,
  kInvalidOption,
  kModel,
  kDetect,
  kLoad,
  kOutOfMemory,
  kProvider,
  kBusy,
  kInstance,
};

struct SoInitError {
  SoInitErrorKind kind = SoInitErrorKind::kNone;
  /** The option the failure names ("" when none: a load, a detection). */
  std::string key;
  std::string message;

  bool failed() const { return kind != SoInitErrorKind::kNone; }

  static SoInitError Of(SoInitErrorKind kind, std::string key, std::string message) {
    SoInitError e;
    e.kind = kind;
    e.key = std::move(key);
    e.message = std::move(message);
    return e;
  }
  static SoInitError Invalid(std::string key, std::string message) {
    return Of(SoInitErrorKind::kInvalidOption, std::move(key), std::move(message));
  }
};

/** A module's codes, one per kind (see the table at the top). */
struct SoModuleCodes {
  constexpr SoModuleCodes(const char* invalid, const char* init, const char* oom, const char* provider,
                          const char* busy, const char* notFound, const char* destroy)
      : invalidArgument(invalid), initFailed(init), outOfMemory(oom), providerFailed(provider),
        instanceBusy(busy), instanceNotFound(notFound), destroyFailed(destroy) {}

  const char* invalidArgument;
  const char* initFailed;
  const char* outOfMemory;
  const char* providerFailed;
  const char* instanceBusy;
  const char* instanceNotFound;
  const char* destroyFailed;

  constexpr const char* destroyError(bool oom) const { return oom ? outOfMemory : destroyFailed; }

  constexpr const char* codeFor(SoInitErrorKind kind) const {
    switch (kind) {
      case SoInitErrorKind::kInvalidOption:
        return invalidArgument;
      case SoInitErrorKind::kOutOfMemory:
        return outOfMemory;
      case SoInitErrorKind::kProvider:
        return providerFailed;
      case SoInitErrorKind::kBusy:
        return instanceBusy;
      case SoInitErrorKind::kInstance:
        return instanceNotFound;
      case SoInitErrorKind::kModel:
      case SoInitErrorKind::kDetect:
      case SoInitErrorKind::kLoad:
      case SoInitErrorKind::kNone:
        break;
    }
    return initFailed;
  }
};

/** The message of an id without a usable engine (kInstance), the same for every module. */
inline std::string SoInstanceNotFoundMessage(const std::string& module, const std::string& id) {
  return "no usable " + module + " engine for instance '" + id +
         "': never initialized, destroyed, or its re-init failed";
}

/** A blank instance id is kInvalidOption (key instanceId); every entry point checks it first. */
inline SoInitError SoCheckInstanceId(const std::string& id) {
  if (so_init::Trimmed(id).empty()) return SoInitError::Invalid("instanceId", "instanceId is required");
  return {};
}

/** The kind of a failed engine load: out of memory, a provider failure, else kLoad. */
inline SoInitError SoLoadError(bool outOfMemory, bool providerFailed, std::string message) {
  const SoInitErrorKind kind = outOfMemory      ? SoInitErrorKind::kOutOfMemory
                               : providerFailed ? SoInitErrorKind::kProvider
                                                : SoInitErrorKind::kLoad;
  return SoInitError::Of(kind, "", std::move(message));
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_ERROR_H
