/**
 * jni_engine_registry.h
 *
 * The JNI side of an engine registry (common/init/SoEngineRegistry.h), the same for every module
 * that migrated to the shared init core: the lease of an instance id (a coded throw when there is
 * no usable engine), the whole init in one call (the option maps, the module's Resolve, the
 * registry re-init with the quiesce hook, the result map with the module's code row) and the
 * deferred-free destroy. A module keeps only what is its own: the Resolve, how its engine loads
 * and which facts the init reports back.
 */

#ifndef SHERPA_ONNX_JNI_ENGINE_REGISTRY_H
#define SHERPA_ONNX_JNI_ENGINE_REGISTRY_H

#include "OptionMap.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "jni/jni_coded.h"
#include "jni/jni_common.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "jni/jni_put.h"
#include "jni/jni_init_value.h"
#include "jni/jni_utf8.h"
#include "ort/NativeRunGuard.h"
#include "sherpa-onnx-detect-jni-common.h"

#include <android/log.h>
#include <jni.h>

#include <exception>
#include <string>
#include <type_traits>
#include <utility>

namespace sherpaonnx {

/** Throws the coded error of a failure (the module's code row); returns false then. */
inline bool JniThrowIfInitFailed(JNIEnv* env, const SoModuleCodes& codes, const SoInitError& error) {
  if (!error.failed()) return true;
  JniThrowCoded(env, codes.codeFor(error.kind), error.message);
  return false;
}

/**
 * The lease of `instanceId`, or none after throwing `<MOD>_INVALID_ARGUMENT` (blank id) /
 * `<MOD>_INSTANCE_NOT_FOUND`. `module` names the engine in the message.
 */
template <class Engine>
SoEngineLease<Engine> JniAcquireOrThrow(JNIEnv* env, SoEngineRegistry<Engine>& registry,
                                        const SoModuleCodes& codes, const char* module, jstring instanceId) {
  const std::string id = JStringToUtf8(env, instanceId);
  if (env->ExceptionCheck()) return {};
  SoRegistryStatus status = SoRegistryStatus::kOk;
  SoEngineLease<Engine> lease = registry.acquire(id, &status);
  if (!lease) JniThrowIfInitFailed(env, codes, SoRegistryError(status, module, id));
  return lease;
}

// The outer init boundary also covers option conversion and result construction. Use only
// ASCII constants here: even converting a dynamic message to UTF-16 can throw bad_alloc.
inline jobject JniInitExceptionResult(JNIEnv* env, const SoModuleCodes& codes, bool oom) noexcept {
  if (env->ExceptionCheck()) return nullptr;
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!map) return nullptr;
  auto putAscii = [&](const char* key, const char* value) {
    if (env->ExceptionCheck()) return false;
    jstring text = env->NewStringUTF(value);
    return text && PutLocal(env, map, put, key, text);
  };
  if (PutBoolean(env, map, put, "success", false) &&
      putAscii("code", oom ? codes.outOfMemory : codes.initFailed) &&
      putAscii("error", oom ? "Out of memory during initialization" : "Native initialization failed")) {
    return map;
  }
  env->DeleteLocalRef(map);
  return nullptr;
}

// Failure reports remain private. Kotlin uses the original JSON for provider-specific rejections.
inline jobject JniInitFailure(JNIEnv* env, const SoModuleCodes& codes, const SoInitError& error,
                              const std::string& report) {
  if (env->ExceptionCheck()) return nullptr;
  auto out = so::Value::MakeMap();
  out.Set("success", so::Value::Bool(false));
  out.Set("code", so::Value::String(codes.codeFor(error.kind)));
  if (!error.message.empty()) out.Set("error", so::Value::String(error.message));
  if (!report.empty()) out.Set("providerReport", so::Value::String(report));
  bool oom = false;
  auto map = SoValueToJObject(env, out, nullptr, &oom);
  if (oom) {
    JniThrowOutOfMemory(env, "Out of memory converting native init failure");
    return nullptr;
  }
  return map ? map : JniInitExceptionResult(env, codes, error.kind == SoInitErrorKind::kOutOfMemory);
}

/**
 * One call for the whole init of an engine. The instance id, the option maps (JavaMapToOptionMap)
 * and the whole config (`resolve(options, modelPaths, &config)`) are resolved first: a failure there
 * leaves the old engine untouched. Then the registry re-inits the id (busy check, close,
 * `quiesce.run()` stops the live pipeline, drain, release, load; common/init/SoEngineRegistry.h)
 * with `load(engine, config) -> Result` (Result: success, executionProvider, providerReport) and
 * `loadError(result)` for a failed load. Returns the result map: success and the provider fields, on
 * failure `code` (the module's code row) and `error`. The describe callback builds the success
 * value from config and result, optionally also taking the validated instance id.
 */
template <class Config, class Result, class Engine, class Resolve, class Load, class LoadError, class Describe>
jobject JniInitializeEngine(JNIEnv* env, SoEngineRegistry<Engine>& registry, const SoModuleCodes& codes,
                            const char* module, const char* logTag, jstring instanceId, jobject options,
                            jobject modelPaths, jobject quiesce, Resolve&& resolve, Load&& load,
                            LoadError&& loadError, Describe&& describe) try {
  const std::string id = JStringToUtf8(env, instanceId);

  if (env->ExceptionCheck()) return nullptr;
  SoInitError error = SoCheckInstanceId(id);
  Config config;
  Result result;
  if (!error.failed()) {
    OptionMap optionMap;
    OptionMap pathMap;
    std::string convert;
    if (!JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = SoInitError::Invalid("options", convert);
    } else if (!JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = SoInitError::Invalid("modelPaths", convert);
    } else {
      error = resolve(optionMap, pathMap, &config);
    }
  }
  // Alignment also returns the validated instance id.
  constexpr bool withId =
      std::is_invocable_r_v<so::Value, Describe, const Config&, const Result&, const std::string&>;
  jobject success = nullptr;
  if (!error.failed()) {
    // No C++ exception crosses the JNI boundary: bad_alloc -> OUT_OF_MEMORY, other -> INIT_FAILED.
    error = SoReinitGuarded(
        registry, module, id,
        [&](Engine& engine) {
          result = load(engine, config);
          if constexpr (withId) {
            if (result.success) success = JniInitSuccess(env, describe(config, result, id));
          } else {
            if (result.success) success = JniInitSuccess(env, describe(config, result));
          }
          return result.success;
        },
        [&] { JniRunRunnable(env, quiesce); }, [&] { return loadError(result); });
  }
  if (error.failed()) {
    __android_log_print(ANDROID_LOG_ERROR, logTag, "nativeInitialize failed id=%s: %s", id.c_str(),
                        error.message.c_str());
  } else {
    __android_log_print(ANDROID_LOG_INFO, logTag, "nativeInitialize ok id=%s", id.c_str());
  }

  if (!error.failed()) return success;
  // A concurrent destroy may have invalidated the candidate after conversion.
  if (success) env->DeleteLocalRef(success);
  return JniInitFailure(env, codes, error, result.providerReport);
} catch (const std::exception& e) {
  return JniInitExceptionResult(env, codes, IsOutOfMemory(e));
} catch (...) {
  return JniInitExceptionResult(env, codes, false);
}

// Last resort when converting the id or the exception text itself failed. The module codes
// and these fixed messages are ASCII. Avoid allocating another C++ string in the handler.
inline void JniThrowDestroyFailure(JNIEnv* env, const SoModuleCodes& codes, bool oom) noexcept {
  JniThrowCodedAscii(env, codes.destroyError(oom), oom ? "Out of memory during destroy" : "Native destroy failed");
}

/**
 * Destroy, deferred-free: the id is gone at once (a new use is `<MOD>_INSTANCE_NOT_FOUND`),
 * `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
 * ends (at once when none runs). Never waits, never busy. An unknown id is a no-op; throws
 * `<MOD>_INVALID_ARGUMENT` for a blank id.
 */
template <class Engine>
void JniUnloadEngine(JNIEnv* env, SoEngineRegistry<Engine>& registry, const SoModuleCodes& codes,
                     const char* module, const char* logTag, jstring instanceId, jobject quiesce) try {
  const std::string id = JStringToUtf8(env, instanceId);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  NativeRunFailure failure;
  if (!SoRemoveGuarded(registry, id, [&] { JniRunRunnable(env, quiesce); }, &status, &failure)) {
    JniThrowCoded(env, codes.destroyError(failure.outOfMemory), failure.message);
    return;
  }
  if (status == SoRegistryStatus::kOk) {
    __android_log_print(ANDROID_LOG_INFO, logTag, "nativeUnload id=%s", id.c_str());
  }
  if (status == SoRegistryStatus::kNotFound) return;
  JniThrowIfInitFailed(env, codes, SoRegistryError(status, module, id));
} catch (const std::exception& e) {
  JniThrowDestroyFailure(env, codes, IsOutOfMemory(e));
} catch (...) {
  JniThrowDestroyFailure(env, codes, false);
}

/** Shutdown has no promise. Log cleanup failures and continue with the remaining registries. */
template <class Engine>
void JniShutdownAll(const char* logTag, SoEngineRegistry<Engine>& registry) noexcept {
  const auto result = SoRemoveAllGuarded(logTag, registry);
  __android_log_print(ANDROID_LOG_INFO, logTag, "nativeShutdownAll removed=%zu", result.removed);
}

template <class Stop>
void JniStopRunsForShutdown(const char* logTag, Stop&& stop) noexcept {
  NativeRunFailure failure;
  if (!GuardNativeRunReport("stop runs", &failure, std::forward<Stop>(stop))) {
    __android_log_print(ANDROID_LOG_ERROR, logTag, "nativeShutdownAll: %s", failure.message.c_str());
  }
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_JNI_ENGINE_REGISTRY_H
