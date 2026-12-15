#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "sherpa-onnx-diarization-streaming-init.h"
#include "sherpa-onnx-diarization-wrapper.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "OptionMap.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_result.h"
#include "DiarizationJsValue.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;

#define DIARIZATION_JNI_TAG "SherpaOnnxDiarizationJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, DIARIZATION_JNI_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, DIARIZATION_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, DIARIZATION_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): one registry per engine
// kind (offline, streaming); every entry point below holds a lease while it touches the engine.
// The embedding model of an offline engine comes from the process-wide embedding model cache
// (speaker-embedding/speaker-embedding-runner.h), not from the speaker embedding registries.
sherpaonnx::SoEngineRegistry<sherpaonnx::DiarizationWrapper> g_diar_offline;
sherpaonnx::SoEngineRegistry<sherpaonnx::StreamingDiarizationWrapper> g_diar_streaming;
using OfflineLease = sherpaonnx::SoEngineLease<sherpaonnx::DiarizationWrapper>;
using StreamingLease = sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper>;

using sherpaonnx::kDiarizationCodes;

OfflineLease AcquireOfflineOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_diar_offline, kDiarizationCodes, "diarization", instanceId);
}

StreamingLease AcquireStreamingOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_diar_streaming, kDiarizationCodes, "streaming diarization",
                                       instanceId);
}

bool PutInt(JNIEnv* env, jobject map, jmethodID putId, const char* key, jint value) {
  jclass intClass = env->FindClass("java/lang/Integer");
  if (!intClass) return false;
  jmethodID valueOf = env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  if (!valueOf) {
    env->DeleteLocalRef(intClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, value);
  env->DeleteLocalRef(intClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  if (!jkey) {
    env->DeleteLocalRef(boxed);
    return false;
  }
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

bool PutFloat(JNIEnv* env, jobject map, jmethodID putId, const char* key, jfloat value) {
  jclass floatClass = env->FindClass("java/lang/Float");
  if (!floatClass) return false;
  jmethodID valueOf = env->GetStaticMethodID(floatClass, "valueOf", "(F)Ljava/lang/Float;");
  if (!valueOf) {
    env->DeleteLocalRef(floatClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(floatClass, valueOf, value);
  env->DeleteLocalRef(floatClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  if (!jkey) {
    env->DeleteLocalRef(boxed);
    return false;
  }
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

}  // namespace

extern "C" {

// One call for the whole offline init (jni/jni_engine_registry.h): the options are resolved first
// (a failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops what runs on it. Returns success with the model facts (the sample rate), or `code` (the
// diarization code row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeInitializeDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject quiesce) {
  using Config = sherpaonnx::DiarizationEngineConfig;
  using Result = sherpaonnx::DiarizationInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_diar_offline, kDiarizationCodes, "diarization", DIARIZATION_JNI_TAG, instanceId, options,
      /*modelPaths=*/nullptr, quiesce,
      [](const sherpaonnx::OptionMap& optionMap, const sherpaonnx::OptionMap& /* paths */, Config* config) {
        return sherpaonnx::ResolveDiarizationInit(optionMap, config);
      },
      [](sherpaonnx::DiarizationWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::DiarizationLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config&, const Result& r) {
        if (r.sampleRate > 0) PutInt(e, map, put, "sampleRate", r.sampleRate);
        if (r.embeddingDim > 0) PutInt(e, map, put, "embeddingDim", r.embeddingDim);
      });
}

// Throws coded DIARIZATION_INVALID_ARGUMENT / DIARIZATION_INSTANCE_NOT_FOUND when the id has no
// usable offline engine, so the check and the answer are one call.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOfflineOrThrow(env, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeProcessDiarizationFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId, jboolean includeOverlap,
    jobject progressCallback) {
  // The run registers first (a destroy / re-init quiesce then sees every run that holds or is about
  // to hold a lease and cancels it), then the instance (blank id, no usable engine: coded) is
  // leased for the whole run: the buffer read and the process call.
  const std::string runId = sherpaonnx::JStringToUtf8(env, instanceId);
  if (env->ExceptionCheck()) return nullptr;
  sherpaonnx::so_run::RunGuard run(sherpaonnx::DiarizationRuns(), runId);
  OfflineLease wrapper = AcquireOfflineOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kDiarization, bufferId, -1, -1, &view)) {
    return nullptr;
  }
  // An empty input (no samples, no data, no rate) never gets here: the acquire above answers it
  // with the module's DIARIZATION_BUFFER_EMPTY, as the start check and iOS do.
  const int32_t n = static_cast<int32_t>(view.count);
  LOGI("nativeProcessDiarizationFromBuffer: n=%d sampleRate=%d", n, view.sampleRate);
  // Progress runs on this thread (the process call is synchronous), so `env`
  // and the local callback ref stay valid inside the lambda.
  sherpaonnx::DiarizationProgressFn onProgress;
  jmethodID onProgressMethod = nullptr;
  if (progressCallback != nullptr) {
    jclass cls = env->GetObjectClass(progressCallback);
    if (env->ExceptionCheck()) {
      if (cls) env->DeleteLocalRef(cls);
      return nullptr;
    }
    if (cls != nullptr) {
      onProgressMethod = env->GetMethodID(cls, "onProgress", "(FLjava/lang/String;II)V");
      env->DeleteLocalRef(cls);
    }
    if (onProgressMethod == nullptr && env->ExceptionCheck()) {
      env->ExceptionClear();
    }
  }
  if (onProgressMethod != nullptr) {
    onProgress = [env, progressCallback, onProgressMethod](const sherpaonnx::DiarizationProgressDto& p) {
      if (env->ExceptionCheck()) return;
      jstring phase = sherpaonnx::NewJStringUtf8(env, p.phase);
      if (env->ExceptionCheck() || !phase) {
        if (phase) env->DeleteLocalRef(phase);
        return;
      }
      env->CallVoidMethod(progressCallback, onProgressMethod, p.fraction, phase, static_cast<jint>(p.current),
                          static_cast<jint>(p.total));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      env->DeleteLocalRef(phase);
    };
  }
  return sherpaonnx::JniResult(env, [&] {
    auto result = wrapper->processMonoSamples(view.data, n, view.sampleRate, includeOverlap == JNI_TRUE,
                                               onProgress, [&run] { return run.IsStopped(); });
    // Android populates the output buffer in Kotlin. The public timeline remains empty.
    auto records = sherpaonnx::BuildDiarizationSegmentsJsValue(result.segments);
    auto out = sherpaonnx::BuildDiarizationProcessJsValue(std::move(result), view.sampleRate);
    out.Set("segmentsToWrite", std::move(records));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeReclusterDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jint numClusters, jfloat threshold,
    jboolean computeConfidence) {
  OfflineLease wrapper = AcquireOfflineOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  LOGI("nativeReclusterDiarization: numClusters=%d threshold=%f computeConfidence=%d", numClusters, threshold,
       computeConfidence == JNI_TRUE ? 1 : 0);
  return sherpaonnx::JniResult(env, [&] {
    return sherpaonnx::BuildDiarizationProcessJsValue(
        wrapper->recluster(numClusters, threshold, computeConfidence == JNI_TRUE));
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeGetClusterEmbeddings(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OfflineLease wrapper = AcquireOfflineOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  return sherpaonnx::JniResult(env, [&] {
    return sherpaonnx::BuildDiarizationClusterEmbeddingsJsValue(wrapper->getClusterEmbeddings());
  });
}

// Cancels the offline runs of the instance (the quiesce step of a re-init or a destroy runs it
// through the `quiesce` Runnable, and cancelDiarization calls it): the runs end with
// DIARIZATION_CANCELLED. A no-op for an id nothing runs on.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeCancelDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  LOGI("nativeCancelDiarization: instanceId=%s", id.c_str());
  sherpaonnx::DiarizationRuns().StopAll(id);
}

// Destroy, deferred-free: the id is gone at once (a new use is DIARIZATION_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops what runs on it, and the engine is released when its last running use ends
// (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeUnloadDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_diar_offline, kDiarizationCodes, "diarization", DIARIZATION_JNI_TAG,
                              instanceId, quiesce);
}

// The streaming init, one call like the offline one. Success carries the model facts the engine
// reports (rate, speakers, feed / stride samples, latency).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeInitializeStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject quiesce) {
  using Config = sherpaonnx::StreamingDiarizationEngineConfig;
  using Result = sherpaonnx::StreamingDiarizationInitResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_diar_streaming, kDiarizationCodes, "streaming diarization", DIARIZATION_JNI_TAG, instanceId, options,
      /*modelPaths=*/nullptr, quiesce,
      [](const sherpaonnx::OptionMap& optionMap, const sherpaonnx::OptionMap& /* paths */, Config* config) {
        return sherpaonnx::ResolveStreamingDiarizationInit(optionMap, config);
      },
      [](sherpaonnx::StreamingDiarizationWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::StreamingDiarizationLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config&, const Result& r) {
        PutInt(e, map, put, "sampleRate", r.sampleRate);
        PutInt(e, map, put, "maxSpeakers", r.maxSpeakers);
        PutInt(e, map, put, "feedSamples", r.feedSamples);
        PutInt(e, map, put, "strideSamples", r.strideSamples);
        PutFloat(e, map, put, "latencySeconds", r.latencySeconds);
      });
}

// The instance first: throws coded DIARIZATION_INVALID_ARGUMENT / DIARIZATION_INSTANCE_NOT_FOUND when
// the id has no usable engine, so the check and the answer are one call. Returns the facts a bridge
// needs of the engine (the model sample rate), read under the lease.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeStreamingInstanceInfo(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutInt(env, map, mapPut, "sampleRate", wrapper->getSampleRate());
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeFeedStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return nullptr;

  return sherpaonnx::JniResult(env, [&] {
    const jsize count = samples ? env->GetArrayLength(samples) : 0;
    if (env->ExceptionCheck()) return so::Value();
    std::vector<float> buf(static_cast<size_t>(count));
    if (count > 0) {
      env->GetFloatArrayRegion(samples, 0, count, buf.data());
      if (env->ExceptionCheck()) return so::Value();
    }
    return sherpaonnx::BuildDiarizationFeedJsValue(wrapper->feed(buf.empty() ? nullptr : buf.data(), buf.size()));
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeFeedStreamingDiarizationFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return nullptr;

  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kDiarization, bufferId, -1, -1, &view)) {
    return nullptr;
  }

  return sherpaonnx::JniResult(env, [&] {
    return sherpaonnx::BuildDiarizationFeedJsValue(wrapper->feed(view.count > 0 ? view.data : nullptr, view.count));
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeFlushStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  return sherpaonnx::JniResult(env, [&] { return sherpaonnx::BuildDiarizationFeedJsValue(wrapper->flush()); });
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeResetStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return;
  wrapper->reset();
}

// Destroy of a streaming engine: deferred-free like the offline one.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeUnloadStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_diar_streaming, kDiarizationCodes, "streaming diarization",
                              DIARIZATION_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniStopRunsForShutdown(DIARIZATION_JNI_TAG, [] { sherpaonnx::DiarizationRuns().StopEverything(); });
  sherpaonnx::JniShutdownAll(DIARIZATION_JNI_TAG ":offline", g_diar_offline);
  sherpaonnx::JniShutdownAll(DIARIZATION_JNI_TAG ":streaming", g_diar_streaming);
}

}  // extern "C"
