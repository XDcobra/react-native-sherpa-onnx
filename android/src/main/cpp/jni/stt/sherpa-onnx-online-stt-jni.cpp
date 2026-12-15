#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-online-stt-init.h"
#include "OptionMap.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "ort/NativeRunGuard.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-path-fill.h"

#include <android/log.h>
#include <jni.h>

#include <memory>
#include <exception>
#include <string>
#include <vector>
#include "jni/jni_common.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;
using sherpaonnx::JStringToUtf8;

#define ONLINE_STT_JNI_TAG "SherpaOnnx:online-stt"
#define LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, ONLINE_STT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, ONLINE_STT_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease for the one native call it makes; the stream calls of a live pipeline lease per
// call, and the registry's quiesce (a re-init or destroy) stops the pipeline first.
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlineSttWrapper> g_online_stt;
using OnlineSttLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper>;

/** Throws the coded error of a failure (the STT code row); returns false then. */
bool ThrowIfFailed(JNIEnv* env, const sherpaonnx::SoInitError& error) {
  if (!error.failed()) return true;
  sherpaonnx::JniThrowCoded(env, sherpaonnx::kSttCodes.codeFor(error.kind), error.message);
  return false;
}

/** The lease of `instanceId`, or none after throwing STT_INVALID_ARGUMENT / STT_INSTANCE_NOT_FOUND. */
OnlineSttLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  const std::string id = JStringToUtf8(env, instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OnlineSttLease lease = g_online_stt.acquire(id, &status);
  if (!lease) ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "STT", id));
  return lease;
}

/**
 * The lease of a stream release, or none without a throw: the engine owns its streams, so a
 * release after the destroy has nothing left to do. Every other stream call of a live pipeline
 * uses AcquireOrThrow: a call that races a destroy or re-init (the registry has closed the id,
 * the pipeline is being stopped) throws STT_INSTANCE_NOT_FOUND, which ends the worker quietly as
 * stopped (SttPipelineWorker) instead of looping on no-ops.
 */
OnlineSttLease LeaseOrNone(JNIEnv* env, jstring instanceId) {
  return g_online_stt.acquire(JStringToUtf8(env, instanceId));
}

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

}  // namespace

extern "C" {

// One call for the whole init. The instance id, the option maps (JavaMapToOptionMap, only the
// keys the caller set, typed) and the whole config (ResolveOnlineSttInit: envelope, rows, scan /
// validate) are resolved first: a failure there leaves the old engine untouched. Then the
// registry re-inits the id (busy check, close, `quiesce.run()` stops the live pipeline, drain,
// release, load; common/init/SoEngineRegistry.h). Returns success, or `code` (the STT code row)
// and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) try {
  const std::string id = JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  sherpaonnx::OnlineSttEngineConfig config;
  sherpaonnx::OnlineSttInitResult load;
  if (!error.failed()) {
    sherpaonnx::OptionMap optionMap;
    sherpaonnx::OptionMap pathMap;
    std::string convert;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("options", convert);
    } else if (!sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("modelPaths", convert);
    } else {
      error = sherpaonnx::ResolveOnlineSttInit(optionMap, pathMap, &config);
    }
  }
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        g_online_stt, "STT", id,
        [&](sherpaonnx::OnlineSttWrapper& engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { sherpaonnx::JniRunRunnable(env, quiesce); }, [&] { return sherpaonnx::OnlineSttLoadError(load); });
  }
  if (error.failed()) {
    LOGE("nativeInitialize failed id=%s: %s", id.c_str(), error.message.c_str());
  } else {
    LOGI("nativeInitialize ok id=%s type=%s", id.c_str(), config.modelType.c_str());
  }

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", !error.failed());
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", load.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", load.providerReport);
  if (error.failed()) {
    sherpaonnx::PutString(env, map, mapPut, "code", sherpaonnx::kSttCodes.codeFor(error.kind));
    sherpaonnx::PutString(env, map, mapPut, "error", error.message);
  }
  return map;
} catch (const std::exception& e) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kSttCodes, sherpaonnx::IsOutOfMemory(e));
} catch (...) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kSttCodes, false);
}

// What the engine of an id runs with (sampleRate), under a lease; throws STT_INVALID_ARGUMENT /
// STT_INSTANCE_NOT_FOUND. The Kotlin side keeps no copy of it.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInstanceInfo(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OnlineSttLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  jclass intClass = env->FindClass("java/lang/Integer");
  jmethodID valueOf = intClass ? env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;") : nullptr;
  if (valueOf) {
    jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, static_cast<jint>(lease->getSampleRate()));
    jstring key = env->NewStringUTF("sampleRate");
    env->CallObjectMethod(map, mapPut, key, boxed);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(boxed);
  }
  if (intClass) env->DeleteLocalRef(intClass);
  return map;
}

// The samples one pipeline worker drains per step (StreamingChunkSize.h): the raw request
// (0 = unset) in, the chunk size out, -1 when the request is rejected.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeResolveChunkSize(
    JNIEnv* /* env */, jclass /* clazz */, jdouble requested, jint sampleRate) {
  int32_t chunkSize = 0;
  if (!sherpaonnx::ResolveOnlineSttChunkSize(requested, sampleRate, &chunkSize)) return -1;
  return chunkSize;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeChunkSizeMessage(
    JNIEnv* env, jclass /* clazz */, jint sampleRate) {
  return sherpaonnx::NewJStringUtf8(env, sherpaonnx::StreamingChunkSizeMessage(sampleRate));
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeCreateStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jstring hotwords) {
  // The start of a pipeline: the instance is checked first (blank id, no usable engine: coded).
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return JNI_FALSE;
  const std::string sid = JStringToUtf8(env, streamId);
  const std::string hw = JStringToUtf8(env, hotwords);
  bool ok = false;
  sherpaonnx::SttNativeFailure failure;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer CreateStream", [&] {
        ok = inst->createStream(sid, hw, &failure);
      })) {
    return JNI_FALSE;
  }
  // A std::bad_alloc is not a plain "stream exists / not ready" false: raise it.
  if (!ok && failure.code == sherpaonnx::kSttErrorOutOfMemory) {
    sherpaonnx::JniThrowOutOfMemory(env, failure.message);
    return JNI_FALSE;
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jint sampleRate, jfloatArray samples) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    const std::string sid = JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineStream AcceptWaveform", [&] {
      inst->acceptWaveform(sid, sampleRate, pcm.data(), pcm.size());
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInputFinished(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (inst) {
    const std::string sid = JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineStream InputFinished", [&] {
      inst->inputFinished(sid);
    });
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeIsReady(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return JNI_FALSE;
  const std::string sid = JStringToUtf8(env, streamId);
  bool ready = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer IsReady", [&] {
        ready = inst->isReady(sid);
      })) {
    return JNI_FALSE;
  }
  return ready ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeDecode(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (inst) {
    const std::string sid = JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer Decode", [&] {
      inst->decode(sid);
    });
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeGetResult(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;  // STT_INSTANCE_NOT_FOUND is pending
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  sherpaonnx::OnlineSttStreamResult result;
  {
    const std::string sid = JStringToUtf8(env, streamId);
    if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer GetResult", [&] {
          result = inst->getResult(sid);
        })) {
      return nullptr;
    }
  }

  sherpaonnx::PutString(env, map, mapPut, "text", result.text);

  jmethodID listAdd = nullptr;
  jobject tokens = NewArrayList(env, &listAdd);
  if (tokens && listAdd) {
    for (const auto& t : result.tokens) {
      jstring js = sherpaonnx::NewJStringUtf8(env, t);
      env->CallBooleanMethod(tokens, listAdd, js);
      env->DeleteLocalRef(js);
    }
    jstring key = env->NewStringUTF("tokens");
    env->CallObjectMethod(map, mapPut, key, tokens);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(tokens);
  }

  jlongArray ts = env->NewLongArray(static_cast<jsize>(result.timestampsUs.size()));
    if (ts) {
      if (!result.timestampsUs.empty()) {
        env->SetLongArrayRegion(ts, 0, static_cast<jsize>(result.timestampsUs.size()),
                                reinterpret_cast<const jlong*>(result.timestampsUs.data()));
      }
      jstring key = env->NewStringUTF("timestampsUs");
    env->CallObjectMethod(map, mapPut, key, ts);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(ts);
  }

  if (result.startTimeUs >= 0) {
    jclass longClass = env->FindClass("java/lang/Long");
    if (longClass) {
      jmethodID box = env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;");
      jobject boxed = env->CallStaticObjectMethod(longClass, box,
                                                  static_cast<jlong>(result.startTimeUs));
      jstring key = env->NewStringUTF("startTimeUs");
      env->CallObjectMethod(map, mapPut, key, boxed);
      env->DeleteLocalRef(key);
      env->DeleteLocalRef(boxed);
      env->DeleteLocalRef(longClass);
    }
  }

  return map;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeIsEndpoint(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return JNI_FALSE;
  const std::string sid = JStringToUtf8(env, streamId);
  bool endpoint = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer IsEndpoint", [&] {
        endpoint = inst->isEndpoint(sid);
      })) {
    return JNI_FALSE;
  }
  return endpoint ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeResetStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (inst) {
    const std::string sid = JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer Reset", [&] {
      inst->resetStream(sid);
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeReleaseStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = LeaseOrNone(env, instanceId);
  if (inst) inst->releaseStream(JStringToUtf8(env, streamId));
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeGetTailPadSamples(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = AcquireOrThrow(env, instanceId);
  if (!inst) return 0;
  return static_cast<jint>(inst->tailPadSamples());
}

// Destroy, deferred-free: the id is gone at once (a new use is STT_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy. An unknown id is a no-op; throws
// STT_INVALID_ARGUMENT for a blank id.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_online_stt, sherpaonnx::kSttCodes, "STT", ONLINE_STT_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniShutdownAll(ONLINE_STT_JNI_TAG, g_online_stt);
}

}  // extern "C"
