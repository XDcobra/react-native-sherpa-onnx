#include "common/ProviderJsValue.h"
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
    jobject quiesce) {
  using Config = sherpaonnx::OnlineSttEngineConfig;
  using Result = sherpaonnx::OnlineSttInitResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_online_stt, sherpaonnx::kSttCodes, "STT", ONLINE_STT_JNI_TAG, instanceId, options, modelPaths,
      quiesce, sherpaonnx::ResolveOnlineSttInit,
      [](sherpaonnx::OnlineSttWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::OnlineSttLoadError(r); },
      [](const Config&, const Result& r) { return sherpaonnx::BuildInitSuccessValue(r); });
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
  return sherpaonnx::FinishMap(env, map, sherpaonnx::PutInt(env, map, mapPut, "sampleRate", lease->getSampleRate()));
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
  sherpaonnx::OnlineSttStreamResult result;
  {
    const std::string sid = JStringToUtf8(env, streamId);
    if (env->ExceptionCheck()) return nullptr;
    if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer GetResult", [&] {
          result = inst->getResult(sid);
        })) {
      return nullptr;
    }
  }

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  const bool complete =
      sherpaonnx::PutString(env, map, mapPut, "text", result.text) &&
      sherpaonnx::PutStringList(env, map, mapPut, "tokens", result.tokens) &&
      sherpaonnx::PutLongArray(env, map, mapPut, "timestampsUs", result.timestampsUs) &&
      (result.startTimeUs < 0 || sherpaonnx::PutLong(env, map, mapPut, "startTimeUs", result.startTimeUs));
  return sherpaonnx::FinishMap(env, map, complete);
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
