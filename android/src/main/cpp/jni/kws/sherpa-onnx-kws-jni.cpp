#include "sherpa-onnx-kws-engine-wrapper.h"
#include "sherpa-onnx-kws-init.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_utf8.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "sherpa-onnx-detect-jni-common.h"

#include <android/log.h>
#include <jni.h>

#include <memory>
#include <string>
#include <vector>
#include "jni/jni_common.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;

#define KWS_JNI_TAG "SherpaOnnx:kws"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, KWS_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, KWS_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::KwsEngineWrapper> g_kws;
using KwsLease = sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper>;

using sherpaonnx::kKwsCodes;

KwsLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_kws, kKwsCodes, "keyword spotting", instanceId);
}

// The lease of an id without a throw: a use that has nothing to do when the engine is gone (a
// worker's stream cleanup; the engine's release freed its streams).
KwsLease AcquireQuiet(JNIEnv* env, jstring instanceId) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  return g_kws.acquire(sherpaonnx::JStringToUtf8(env, instanceId), &status);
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

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options (the model paths are
// options of this module) are resolved first (a failure leaves the old engine untouched), then the
// registry re-inits the id and `quiesce.run()` stops the live pipeline. Returns success, or `code`
// (the KWS code row) and `error`, with the provider fields either way. The init result carries no
// model fact: the spotter's input rate is read through nativeInstanceInfo, under its own lease.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject quiesce) {
  using Config = sherpaonnx::KwsEngineConfig;
  using Result = sherpaonnx::KwsEngineInitResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_kws, kKwsCodes, "keyword spotting", KWS_JNI_TAG, instanceId, options, /*modelPaths=*/nullptr, quiesce,
      sherpaonnx::ResolveKwsInit,
      [](sherpaonnx::KwsEngineWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::KwsLoadError(r.outOfMemory, r.providerFailed, r.error); },
      // No model fact to add (the input rate comes from nativeInstanceInfo).
      [](JNIEnv*, jobject, jmethodID, const Config&, const Result&) {});
}

// The instance first: throws coded KWS_INVALID_ARGUMENT / KWS_INSTANCE_NOT_FOUND when the id has no
// usable engine, so the check and the answer are one call. Returns the spotter's input rate.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeInstanceInfo(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutLong(env, map, mapPut, "sampleRate", inst->getSampleRate());
  return map;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeCreateStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jstring keywords) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return JNI_FALSE;
  bool ok = false;
  const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
  const std::string kw = sherpaonnx::JStringToUtf8(env, keywords);
  if (!sherpaonnx::JniGuardNativeRun(env, "KWS createStream", [&] {
        ok = inst->createStream(sid, kw);
      })) {
    return JNI_FALSE;
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jint sampleRate, jfloatArray samples) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "KWS acceptWaveform", [&] {
      inst->acceptWaveform(sid, sampleRate, pcm.data(), pcm.size());
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeInputFinished(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (inst) {
    const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "KWS inputFinished", [&] {
      inst->inputFinished(sid);
    });
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeIsReady(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return JNI_FALSE;
  const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
  bool ready = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "KWS isReady", [&] {
        ready = inst->isReady(sid);
      })) {
    return JNI_FALSE;
  }
  return ready ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeDecode(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (inst) {
    const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxDecodeKeywordStream", [&] {
      inst->decode(sid);
    });
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeGetResult(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  sherpaonnx::KwsEngineStreamResult result;
  if (inst) {
    const std::string sid = sherpaonnx::JStringToUtf8(env, streamId);
    if (!sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxGetKeywordResult", [&] {
          result = inst->getResult(sid);
        })) {
      return nullptr;
    }
  }

  sherpaonnx::PutString(env, map, mapPut, "keyword", result.keyword);
  PutLong(env, map, mapPut, "startUs", static_cast<jlong>(result.startUs));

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

  return map;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeResetStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireQuiet(env, instanceId);
  if (inst) {
    inst->resetStream(sherpaonnx::JStringToUtf8(env, streamId));
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeReleaseStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  KwsLease inst = AcquireQuiet(env, instanceId);
  if (inst) {
    inst->releaseStream(sherpaonnx::JStringToUtf8(env, streamId));
  }
}

// The samples one pipeline worker drains per step (StreamingChunkSize.h): the raw request
// (0 = unset) in, the chunk size out, -1 when the request is rejected.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeResolveChunkSize(
    JNIEnv* /* env */, jclass /* clazz */, jdouble requested, jint sampleRate) {
  int32_t chunkSize = 0;
  if (!sherpaonnx::ResolveKwsChunkSize(requested, sampleRate, &chunkSize)) return -1;
  return chunkSize;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeChunkSizeMessage(
    JNIEnv* env, jclass /* clazz */, jint sampleRate) {
  return sherpaonnx::NewJStringUtf8(env, sherpaonnx::StreamingChunkSizeMessage(sampleRate));
}

// Destroy, deferred-free: the id is gone at once (a new use is KWS_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_kws, kKwsCodes, "keyword spotting", KWS_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_kws.removeAll();
  LOGI("nativeShutdownAll removed=%zu", removed);
}

}  // extern "C"
