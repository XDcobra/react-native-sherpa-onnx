#include "sherpa-onnx-vad-engine-wrapper.h"
#include "sherpa-onnx-vad-init.h"
#include "OptionMap.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "jni/jni_coded.h"
#include "ort/NativeRunGuard.h"
#include "jni/jni_engine_registry.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "jni/offline_pcm_view.h"
#include "jni/jni_native_guard.h"

#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <exception>
#include <string>
#include <unordered_map>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;

#define VAD_JNI_TAG "SherpaOnnx:vad"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, VAD_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, VAD_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> g_vad;
using VadLease = sherpaonnx::SoEngineLease<sherpaonnx::VadEngineWrapper>;

jobject NewArrayList(JNIEnv* env, jmethodID* outAdd) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID init = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID add =
      env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  if (!init || !add) {
    env->DeleteLocalRef(listClass);
    return nullptr;
  }
  jobject list = env->NewObject(listClass, init);
  env->DeleteLocalRef(listClass);
  if (!list) return nullptr;
  *outAdd = add;
  return list;
}

bool PutInt(JNIEnv* env, jobject map, jmethodID putId, const char* key,
            jint value) {
  jclass intClass = env->FindClass("java/lang/Integer");
  if (!intClass) return false;
  jmethodID valueOf =
      env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  if (!valueOf) {
    env->DeleteLocalRef(intClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, value);
  env->DeleteLocalRef(intClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

bool PutLong(JNIEnv* env, jobject map, jmethodID putId, const char* key,
             jlong value) {
  jclass longClass = env->FindClass("java/lang/Long");
  if (!longClass) return false;
  jmethodID valueOf =
      env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;");
  if (!valueOf) {
    env->DeleteLocalRef(longClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(longClass, valueOf, value);
  env->DeleteLocalRef(longClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

/** Throws the coded error of a failure (the VAD code row); returns false then. */
bool ThrowIfFailed(JNIEnv* env, const sherpaonnx::SoInitError& error) {
  if (!error.failed()) return true;
  sherpaonnx::JniThrowCoded(env, sherpaonnx::kVadCodes.codeFor(error.kind), error.message);
  return false;
}

/** The lease of `instanceId`, or none after throwing VAD_INVALID_ARGUMENT / VAD_INSTANCE_NOT_FOUND. */
VadLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  VadLease lease = g_vad.acquire(id, &status);
  if (!lease) ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "VAD", id));
  return lease;
}

jobject SegmentList(JNIEnv* env, const std::vector<sherpaonnx::VadEngineSegment>& segments) {
  jmethodID listAdd = nullptr;
  jobject list = NewArrayList(env, &listAdd);
  if (!list) return nullptr;
  for (const auto& seg : segments) {
    jmethodID mapPut = nullptr;
    jobject map = NewHashMap(env, &mapPut);
    if (!map) continue;
    PutLong(env, map, mapPut, "startSample", static_cast<jlong>(seg.startSample));
    PutLong(env, map, mapPut, "endSample", static_cast<jlong>(seg.endSample));
    PutLong(env, map, mapPut, "durationUs", static_cast<jlong>(seg.durationUs));
    env->CallBooleanMethod(list, listAdd, map);
    env->DeleteLocalRef(map);
  }
  return list;
}

}  // namespace

extern "C" {

// One call for the whole init. The instance id, the option maps (JavaMapToOptionMap) and the
// whole config (ResolveVadInit: envelope, rows, detect, validate) are resolved first: a failure
// there leaves the old engine untouched. Then the registry re-inits the id (busy check, close,
// `quiesce.run()` stops the live pipeline, drain, release, load; common/init/SoEngineRegistry.h).
// Returns success, or `code` (the VAD code row) and `error`, with the provider fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options,
    jobject modelPaths, jobject quiesce) try {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  sherpaonnx::VadEngineConfig config;
  sherpaonnx::VadEngineInitializeResult load;
  if (!error.failed()) {
    sherpaonnx::OptionMap optionMap;
    sherpaonnx::OptionMap pathMap;
    std::string convert;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("options", convert);
    } else if (!sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("modelPaths", convert);
    } else {
      error = sherpaonnx::ResolveVadInit(optionMap, pathMap, &config);
    }
  }
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        g_vad, "VAD", id,
        [&](sherpaonnx::VadEngineWrapper& engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { sherpaonnx::JniRunRunnable(env, quiesce); }, [&] { return sherpaonnx::VadLoadError(load); });
  }
  if (error.failed()) {
    LOGE("nativeInitialize failed id=%s: %s", id.c_str(), error.message.c_str());
  } else {
    LOGI("nativeInitialize ok id=%s type=%s window=%d", id.c_str(), config.modelType.c_str(), config.windowSize);
  }

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", !error.failed());
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", load.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", load.providerReport);
  if (error.failed()) {
    sherpaonnx::PutString(env, map, mapPut, "code", sherpaonnx::kVadCodes.codeFor(error.kind));
    sherpaonnx::PutString(env, map, mapPut, "error", error.message);
  }
  return map;
} catch (const std::exception& e) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kVadCodes, sherpaonnx::IsOutOfMemory(e));
} catch (...) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kVadCodes, false);
}

// What the engine of an id runs with (sampleRate, windowSize, modelType), under a lease; throws
// VAD_INVALID_ARGUMENT / VAD_INSTANCE_NOT_FOUND. The Kotlin side keeps no copy of it.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeInstanceInfo(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(lease->sampleRate()));
  PutInt(env, map, mapPut, "windowSize", static_cast<jint>(lease->windowSize()));
  return map;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", [&] {
      lease->acceptWaveform(pcm.data(), static_cast<int32_t>(pcm.size()));
    });
  }
}

// The whole offline run under one lease: reset, the buffer in windows of the engine, flush, pop.
// Returns { chunks, sampleRate, segments }; throws the coded failure of the instance or the
// buffer (missing, file changed, bad range), or the engine failure.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeRunOffline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;

  PaOfflineSampleView view;
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kVad, bufferId, -1, -1, &view)) {
    return nullptr;
  }

  const int32_t frame = lease->windowSize();
  const int32_t n = static_cast<int32_t>(
      std::min(view.count, static_cast<size_t>(std::numeric_limits<int32_t>::max())));
  const float* data = view.data;
  jint chunks = 0;
  std::vector<sherpaonnx::VadEngineSegment> segments;
  const bool ran = sherpaonnx::JniGuardNativeRun(
      env, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", [&] {
        lease->reset();
        for (int32_t idx = 0; data != nullptr && idx < n;) {
          const int32_t end = std::min(idx + frame, n);
          // The last window may be partial: the detector keeps the leftover samples. Flush adds
          // them to an open segment; without one the engine wrapper's flush scores them in a
          // zero-padded window, so speech starting there is kept.
          lease->acceptWaveform(data + idx, end - idx);
          chunks += 1;
          idx = end;
        }
        lease->flush();
        segments = lease->popSegments();
      });
  if (!ran) return nullptr;

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutInt(env, map, mapPut, "chunks", chunks);
  // The samples the run read (the buffer's own count).
  PutInt(env, map, mapPut, "frameCount", static_cast<jint>(n));
  PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(lease->sampleRate()));
  jobject list = SegmentList(env, segments);
  if (list != nullptr) {
    jstring key = env->NewStringUTF("segments");
    env->CallObjectMethod(map, mapPut, key, list);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(list);
  }
  return map;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeFlush(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return;
  sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorFlush", [&] { lease->flush(); });
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeReset(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return;
  sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorReset", [&] { lease->reset(); });
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeIsSpeechDetected(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return JNI_FALSE;
  return lease->isSpeechDetected() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativePopSegments(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  VadLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  std::vector<sherpaonnx::VadEngineSegment> segments;
  if (!sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorFront", [&] {
        segments = lease->popSegments();
      })) {
    return nullptr;
  }
  return SegmentList(env, segments);
}

// Destroy, deferred-free: the id is gone at once (a new use is VAD_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy. An unknown id is a no-op; throws
// VAD_INVALID_ARGUMENT for a blank id.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_vad, sherpaonnx::kVadCodes, "VAD", VAD_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniShutdownAll(VAD_JNI_TAG, g_vad);
}

}  // extern "C"
