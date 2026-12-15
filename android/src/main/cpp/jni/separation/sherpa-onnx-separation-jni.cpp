#include "separation/SeparationJsValue.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-separation-init.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_coded.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_native_guard.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

#define SEPARATION_JNI_TAG "SherpaOnnxSeparationJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, SEPARATION_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, SEPARATION_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::SeparationWrapper> g_separation;
using SeparationLease = sherpaonnx::SoEngineLease<sherpaonnx::SeparationWrapper>;

using sherpaonnx::kSeparationCodes;

SeparationLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_separation, kSeparationCodes, "separation", instanceId);
}

/** The stems of a result as a float[][]; null after a throw (out of memory). */
jobjectArray StemsToJava(JNIEnv* env, const sherpaonnx::SeparationProcessResult& result) {
  if (result.stems.size() > std::numeric_limits<jsize>::max()) {
    sherpaonnx::JniThrowOutOfMemory(env, "Too many separation stems for a Java array");
    return nullptr;
  }
  jclass floatArrayClass = env->FindClass("[F");
  if (env->ExceptionCheck() || !floatArrayClass) {
    if (floatArrayClass) env->DeleteLocalRef(floatArrayClass);
    return nullptr;
  }
  jobjectArray out =
      env->NewObjectArray(static_cast<jsize>(result.stems.size()), floatArrayClass, nullptr);
  env->DeleteLocalRef(floatArrayClass);
  if (env->ExceptionCheck() || !out) {
    if (out) env->DeleteLocalRef(out);
    sherpaonnx::JniThrowOutOfMemory(
        env, "Not enough memory for offline source separation (JNI allocation failed)");
    return nullptr;
  }
  for (jsize i = 0; i < static_cast<jsize>(result.stems.size()); ++i) {
    const auto& stem = result.stems[static_cast<size_t>(i)];
    if (stem.samples.size() > std::numeric_limits<jsize>::max()) {
      env->DeleteLocalRef(out);
      sherpaonnx::JniThrowOutOfMemory(env, "Separation stem exceeds Java array size");
      return nullptr;
    }
    jfloatArray stemArray = env->NewFloatArray(static_cast<jsize>(stem.samples.size()));
    if (env->ExceptionCheck() || !stemArray) {
      if (stemArray) env->DeleteLocalRef(stemArray);
      env->DeleteLocalRef(out);
      sherpaonnx::JniThrowOutOfMemory(
          env, "Not enough memory for offline source separation (JNI allocation failed)");
      return nullptr;
    }
    if (!stem.samples.empty()) {
      env->SetFloatArrayRegion(
          stemArray, 0, static_cast<jsize>(stem.samples.size()), stem.samples.data());
    }
    if (!env->ExceptionCheck()) env->SetObjectArrayElement(out, i, stemArray);
    env->DeleteLocalRef(stemArray);
    if (env->ExceptionCheck()) {
      env->DeleteLocalRef(out);
      return nullptr;
    }
  }
  return out;
}

/** Throws the failure of a process call (out of memory, provider, or the engine's text); false then. */
bool ThrowIfProcessFailed(JNIEnv* env, const sherpaonnx::SeparationProcessResult& result) {
  if (result.success) return true;
  LOGE("process failed: %s", result.error.c_str());
  // Surface the engine's text to Kotlin instead of a bare null.
  if (result.outOfMemory) {
    sherpaonnx::JniThrowOutOfMemory(env, result.error);
  } else if (!result.errorCode.empty()) {
    // SEPARATION_PROVIDER_FAILED: the Kotlin side rejects with the code and the provider.
    sherpaonnx::JniThrowCoded(env, result.errorCode.c_str(), result.error);
  } else if (!result.error.empty()) {
    sherpaonnx::JniThrowRuntimeException(env, result.error);
  }
  return false;
}

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops the live pipeline. Returns success with the model facts, or `code` (the separation code
// row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  using Config = sherpaonnx::SeparationEngineConfig;
  using Result = sherpaonnx::SeparationInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_separation, kSeparationCodes, "separation", SEPARATION_JNI_TAG, instanceId, options, modelPaths,
      quiesce, sherpaonnx::ResolveSeparationInit,
      [](sherpaonnx::SeparationWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::SeparationLoadError(r); },
      [](const Config&, const Result& r) {
        return sherpaonnx::BuildSeparationInitJsValue(r);
      });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeProcessSeparation(
    JNIEnv* env,
    jclass /* clazz */,
    jstring instanceId,
    jfloatArray samples,
    jint sampleRate
) {
  try {
    // The instance first (blank id, no usable engine: coded), under a lease for the whole call.
    SeparationLease lease = AcquireOrThrow(env, instanceId);
    if (!lease) return nullptr;
    const std::string instanceIdStr = sherpaonnx::JStringToUtf8(env, instanceId);
    if (env->ExceptionCheck()) return nullptr;

    jsize n = env->GetArrayLength(samples);
    if (env->ExceptionCheck()) return nullptr;
    if (n <= 0 || sampleRate <= 0) {
      LOGE(
          "nativeProcessSeparation: invalid input instanceId=%s n=%d sampleRate=%d",
          instanceIdStr.c_str(),
          static_cast<int>(n),
          sampleRate
      );
      return nullptr;
    }
    LOGI(
        "nativeProcessSeparation: instanceId=%s n=%d sampleRate=%d",
        instanceIdStr.c_str(),
        static_cast<int>(n),
        sampleRate
    );
    std::vector<float> input(static_cast<size_t>(n));
    env->GetFloatArrayRegion(samples, 0, n, input.data());
    if (env->ExceptionCheck()) return nullptr;

    const sherpaonnx::SeparationProcessResult result =
        lease->processMonoSamples(input.data(), static_cast<int32_t>(n), sampleRate);
    if (!ThrowIfProcessFailed(env, result)) return nullptr;
    LOGI(
        "nativeProcessSeparation ok: instanceId=%s stems=%zu",
        instanceIdStr.c_str(),
        result.stems.size()
    );

    return StemsToJava(env, result);
  } catch (const std::bad_alloc&) {
    sherpaonnx::JniThrowOutOfMemory(
          env, "Not enough memory for offline source separation (JNI allocation failed)");
    return nullptr;
  }
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeProcessSeparationFromBuffer(
    JNIEnv* env,
    jclass /* clazz */,
    jstring instanceId,
    jstring bufferId,
    jobject progressCallback,
    jintArray outSampleRate
) {
  try {
    // The instance first (blank id, no usable engine: coded), under a lease for the whole run: the
    // buffer read, the process call and the model rate the stems come back at.
    SeparationLease lease = AcquireOrThrow(env, instanceId);
    if (!lease) return nullptr;
    const std::string instanceIdStr = sherpaonnx::JStringToUtf8(env, instanceId);
    if (env->ExceptionCheck()) return nullptr;
    PaOfflineSampleView view;
    // The coded failure of the buffer itself (missing, file changed, bad range).
    if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kSeparation, bufferId, -1, -1, &view)) {
      return nullptr;
    }
    const int32_t n = static_cast<int32_t>(view.count);
    LOGI(
        "nativeProcessSeparationFromBuffer: instanceId=%s n=%d sampleRate=%d",
        instanceIdStr.c_str(),
        n,
        view.sampleRate
    );

    // Progress runs on this thread (the process call is synchronous), so `env` and the
    // local callback ref stay valid inside the lambda.
    sherpaonnx::SeparationProgressFn onProgress;
    jmethodID onProgressMethod = nullptr;
    if (progressCallback != nullptr) {
      jclass cls = env->GetObjectClass(progressCallback);
      if (cls != nullptr) {
        onProgressMethod = env->GetMethodID(cls, "onProgress", "(II)V");
        env->DeleteLocalRef(cls);
      }
      if (onProgressMethod == nullptr && env->ExceptionCheck()) {
        env->ExceptionClear();
      }
    }
    if (onProgressMethod != nullptr) {
      onProgress = [env, progressCallback, onProgressMethod](int32_t done, int32_t total) {
        env->CallVoidMethod(progressCallback, onProgressMethod, static_cast<jint>(done),
                            static_cast<jint>(total));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        }
      };
    }

    const sherpaonnx::SeparationProcessResult result =
        lease->processMonoSamples(view.data, n, view.sampleRate, onProgress);
    if (!ThrowIfProcessFailed(env, result)) return nullptr;
    if (outSampleRate != nullptr && env->GetArrayLength(outSampleRate) > 0) {
      const jint rate = static_cast<jint>(lease->getSampleRate());
      env->SetIntArrayRegion(outSampleRate, 0, 1, &rate);
    }
    if (env->ExceptionCheck()) return nullptr;
    return StemsToJava(env, result);
  } catch (const std::bad_alloc&) {
    sherpaonnx::JniThrowOutOfMemory(
          env, "Not enough memory for offline source separation (JNI allocation failed)");
    return nullptr;
  }
}

// The model facts of the engine of an id (under a lease); throw coded SEPARATION_INVALID_ARGUMENT /
// SEPARATION_INSTANCE_NOT_FOUND when the id has no usable engine, so the check and the answer are one call.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeGetSeparationSampleRate(
    JNIEnv* env,
    jclass /* clazz */,
    jstring instanceId
) {
  SeparationLease lease = AcquireOrThrow(env, instanceId);
  return lease ? lease->getSampleRate() : 0;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeGetSeparationNumStems(
    JNIEnv* env,
    jclass /* clazz */,
    jstring instanceId
) {
  SeparationLease lease = AcquireOrThrow(env, instanceId);
  return lease ? lease->getNumStems() : 0;
}

// Destroy, deferred-free: the id is gone at once (a new use is SEPARATION_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeUnload(
    JNIEnv* env,
    jclass /* clazz */,
    jstring instanceId,
    jobject quiesce
) {
  sherpaonnx::JniUnloadEngine(env, g_separation, kSeparationCodes, "separation", SEPARATION_JNI_TAG, instanceId,
                              quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_separation_facade_SherpaOnnxSeparationHelper_nativeShutdownAll(
    JNIEnv* /* env */,
    jclass /* clazz */
) {
  sherpaonnx::JniShutdownAll(SEPARATION_JNI_TAG, g_separation);
}

}  // extern "C"
