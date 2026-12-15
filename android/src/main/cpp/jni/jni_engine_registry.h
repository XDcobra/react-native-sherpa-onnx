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

#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "jni/jni_coded.h"
#include "jni/jni_common.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"
#include "sherpa-onnx-detect-jni-common.h"

#include <android/log.h>
#include <jni.h>

#include <string>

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
  SoRegistryStatus status = SoRegistryStatus::kOk;
  SoEngineLease<Engine> lease = registry.acquire(id, &status);
  if (!lease) JniThrowIfInitFailed(env, codes, SoRegistryError(status, module, id));
  return lease;
}

/**
 * One call for the whole init of an engine. The instance id, the option maps (JavaMapToOptionMap)
 * and the whole config (`resolve(options, modelPaths, &config)`) are resolved first: a failure there
 * leaves the old engine untouched. Then the registry re-inits the id (busy check, close,
 * `quiesce.run()` stops the live pipeline, drain, release, load; common/init/SoEngineRegistry.h)
 * with `load(engine, config) -> Result` (Result: success, executionProvider, providerReport) and
 * `loadError(result)` for a failed load. Returns the result map: success and the provider fields, on
 * failure `code` (the module's code row) and `error`, on success what `describe(env, map, put,
 * config, result)` adds (the model facts).
 */
template <class Config, class Result, class Engine, class Resolve, class Load, class LoadError, class Describe>
jobject JniInitializeEngine(JNIEnv* env, SoEngineRegistry<Engine>& registry, const SoModuleCodes& codes,
                            const char* module, const char* logTag, jstring instanceId, jobject options,
                            jobject modelPaths, jobject quiesce, Resolve&& resolve, Load&& load,
                            LoadError&& loadError, Describe&& describe) {
  const std::string id = JStringToUtf8(env, instanceId);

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
  if (!error.failed()) {
    // No C++ exception crosses the JNI boundary: bad_alloc -> OUT_OF_MEMORY, other -> INIT_FAILED.
    error = SoReinitGuarded(
        registry, module, id,
        [&](Engine& engine) {
          result = load(engine, config);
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

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutBoolean(env, map, mapPut, "success", !error.failed());
  PutString(env, map, mapPut, "executionProvider", result.executionProvider);
  PutString(env, map, mapPut, "providerReport", result.providerReport);
  if (error.failed()) {
    PutString(env, map, mapPut, "code", codes.codeFor(error.kind));
    PutString(env, map, mapPut, "error", error.message);
    return map;
  }
  describe(env, map, mapPut, config, result);
  return map;
}

/** Puts the detected models of an init as the `detectedModels` list of a result map. */
template <class Models>
void JniPutDetectedModels(JNIEnv* env, jobject map, jmethodID mapPut, const Models& models) {
  if (jobject list = BuildDetectedModelsList(env, models)) {
    jstring key = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, key, list);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(list);
  }
}

/**
 * Destroy, deferred-free: the id is gone at once (a new use is `<MOD>_INSTANCE_NOT_FOUND`),
 * `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
 * ends (at once when none runs). Never waits, never busy. An unknown id is a no-op; throws
 * `<MOD>_INVALID_ARGUMENT` for a blank id.
 */
template <class Engine>
void JniUnloadEngine(JNIEnv* env, SoEngineRegistry<Engine>& registry, const SoModuleCodes& codes,
                     const char* module, const char* logTag, jstring instanceId, jobject quiesce) {
  const std::string id = JStringToUtf8(env, instanceId);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  // No C++ exception crosses the JNI boundary: a throwing release / quiesce becomes a Java
  // exception (Kotlin rejects it with the module's DESTROY_FAILED), bad_alloc the OOM exception.
  if (!JniGuardNativeRun(env, module, [&] { status = registry.remove(id, [&] { JniRunRunnable(env, quiesce); }); })) {
    return;
  }
  if (status == SoRegistryStatus::kOk) {
    __android_log_print(ANDROID_LOG_INFO, logTag, "nativeUnload id=%s", id.c_str());
  }
  if (status == SoRegistryStatus::kNotFound) return;
  JniThrowIfInitFailed(env, codes, SoRegistryError(status, module, id));
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_JNI_ENGINE_REGISTRY_H
