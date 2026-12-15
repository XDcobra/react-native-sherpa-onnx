#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "sherpa-onnx-diarization-streaming-init.h"
#include "sherpa-onnx-diarization-wrapper.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "OptionMap.h"
#include "jni/jni_engine_registry.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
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

jobject DiarizationProcessResultToJava(
    JNIEnv* env,
    const sherpaonnx::DiarizationProcessResult& result,
    int inputSampleRate = 0
) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  sherpaonnx::PutString(env, map, mapPut, "errorCode", result.errorCode);
  PutInt(env, map, mapPut, "numSpeakers", result.numSpeakers);
  if (result.sampleRate > 0) {
    PutInt(env, map, mapPut, "sampleRate", result.sampleRate);
  }
  // The rate of the buffer a buffer run read (the segment samples are in it).
  if (inputSampleRate > 0) {
    PutInt(env, map, mapPut, "inputSampleRate", inputSampleRate);
  }

  jclass listClass = env->FindClass("java/util/ArrayList");
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!listClass || !mapClass) {
    if (listClass) env->DeleteLocalRef(listClass);
    if (mapClass) env->DeleteLocalRef(mapClass);
    return map;
  }
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID segPut =
      env->GetMethodID(mapClass, "put",
                       "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!listInit || !listAdd || !mapInit || !segPut) {
    env->DeleteLocalRef(listClass);
    env->DeleteLocalRef(mapClass);
    return map;
  }

  jobject segments = env->NewObject(listClass, listInit);
  if (segments) {
    for (const auto& seg : result.segments) {
      jobject segMap = env->NewObject(mapClass, mapInit);
      if (!segMap) continue;
      PutFloat(env, segMap, segPut, "start", seg.start);
      PutFloat(env, segMap, segPut, "end", seg.end);
      PutInt(env, segMap, segPut, "speaker", seg.speaker);
      // Omit unavailable sentinel (-2) so JS can treat missing as undefined.
      if (seg.confidence > -1.5f) {
        PutFloat(env, segMap, segPut, "confidence", seg.confidence);
      }
      env->CallBooleanMethod(segments, listAdd, segMap);
      env->DeleteLocalRef(segMap);
    }
    jstring keySegments = env->NewStringUTF("segments");
    env->CallObjectMethod(map, mapPut, keySegments, segments);
    env->DeleteLocalRef(keySegments);
    env->DeleteLocalRef(segments);
  }

  if (!result.speakersPerFrame.empty()) {
    jobject spf = env->NewObject(listClass, listInit);
    if (spf) {
      jclass intClass = env->FindClass("java/lang/Integer");
      jmethodID intValueOf =
          intClass ? env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;")
                   : nullptr;
      if (intClass && intValueOf) {
        for (int32_t v : result.speakersPerFrame) {
          jobject boxed = env->CallStaticObjectMethod(intClass, intValueOf, static_cast<jint>(v));
          if (boxed) {
            env->CallBooleanMethod(spf, listAdd, boxed);
            env->DeleteLocalRef(boxed);
          }
        }
        env->DeleteLocalRef(intClass);
      }
      jstring keySpf = env->NewStringUTF("speakersPerFrame");
      env->CallObjectMethod(map, mapPut, keySpf, spf);
      env->DeleteLocalRef(keySpf);
      env->DeleteLocalRef(spf);
    }
  }

  env->DeleteLocalRef(listClass);
  env->DeleteLocalRef(mapClass);
  return map;
}


jobject SegmentListToArrayList(
    JNIEnv* env,
    const std::vector<sherpaonnx::StreamingDiarizationSegmentDto>& segments) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!listClass || !mapClass) {
    if (listClass) env->DeleteLocalRef(listClass);
    if (mapClass) env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut =
      env->GetMethodID(mapClass, "put",
                       "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");

  jobject list = env->NewObject(listClass, listInit);
  env->DeleteLocalRef(listClass);
  if (!list) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  for (const auto& s : segments) {
    jobject m = env->NewObject(mapClass, mapInit);
    if (!m) continue;
    PutFloat(env, m, mapPut, "start", s.start);
    PutFloat(env, m, mapPut, "end", s.end);
    PutInt(env, m, mapPut, "speaker", s.speaker);
    env->CallBooleanMethod(list, listAdd, m);
    env->DeleteLocalRef(m);
  }
  env->DeleteLocalRef(mapClass);
  return list;
}

jobject StreamingFeedResultToHashMap(
    JNIEnv* env,
    const sherpaonnx::StreamingDiarizationFeedResult& result) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map || !mapPut) return nullptr;

  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  if (!result.error.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  }
  if (!result.errorCode.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode", result.errorCode);
  }

  jobject list = SegmentListToArrayList(env, result.segments);
  if (list) {
    jstring key = env->NewStringUTF("segments");
    env->CallObjectMethod(map, mapPut, key, list);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(list);
  }

  return map;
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
      jstring phase = env->NewStringUTF(p.phase.c_str());
      env->CallVoidMethod(progressCallback, onProgressMethod, p.fraction, phase, static_cast<jint>(p.current),
                          static_cast<jint>(p.total));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      if (phase != nullptr) {
        env->DeleteLocalRef(phase);
      }
    };
  }
  sherpaonnx::DiarizationProcessResult result =
      wrapper->processMonoSamples(view.data, n, view.sampleRate, includeOverlap == JNI_TRUE, onProgress,
                                  [&run] { return run.IsStopped(); });
  return DiarizationProcessResultToJava(env, result, static_cast<int>(view.sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeReclusterDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jint numClusters, jfloat threshold,
    jboolean computeConfidence) {
  OfflineLease wrapper = AcquireOfflineOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  LOGI("nativeReclusterDiarization: numClusters=%d threshold=%f computeConfidence=%d", numClusters, threshold,
       computeConfidence == JNI_TRUE ? 1 : 0);
  return DiarizationProcessResultToJava(
      env, wrapper->recluster(numClusters, threshold, computeConfidence == JNI_TRUE));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeGetClusterEmbeddings(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OfflineLease wrapper = AcquireOfflineOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  const std::vector<sherpaonnx::DiarizationClusterEmbeddingDto> embeddings = wrapper->getClusterEmbeddings();

  jclass listClass = env->FindClass("java/util/ArrayList");
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!listClass || !mapClass) {
    if (listClass) env->DeleteLocalRef(listClass);
    if (mapClass) env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(mapClass, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!listInit || !listAdd || !mapInit || !mapPut) {
    env->DeleteLocalRef(listClass);
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  jobject list = env->NewObject(listClass, listInit);
  env->DeleteLocalRef(listClass);
  if (!list) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  for (const auto& entry : embeddings) {
    jobject map = env->NewObject(mapClass, mapInit);
    if (!map) continue;
    PutInt(env, map, mapPut, "speaker", entry.speaker);
    jfloatArray embArray = env->NewFloatArray(static_cast<jsize>(entry.embedding.size()));
    if (embArray) {
      if (!entry.embedding.empty()) {
        env->SetFloatArrayRegion(embArray, 0, static_cast<jsize>(entry.embedding.size()), entry.embedding.data());
      }
      jstring keyEmb = env->NewStringUTF("embedding");
      env->CallObjectMethod(map, mapPut, keyEmb, embArray);
      env->DeleteLocalRef(keyEmb);
      env->DeleteLocalRef(embArray);
    }
    env->CallBooleanMethod(list, listAdd, map);
    env->DeleteLocalRef(map);
  }
  env->DeleteLocalRef(mapClass);
  return list;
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

  jsize count = samples ? env->GetArrayLength(samples) : 0;
  std::vector<float> buf;
  if (count > 0) {
    buf.resize(static_cast<size_t>(count));
    env->GetFloatArrayRegion(samples, 0, count, buf.data());
  }

  auto res = wrapper->feed(buf.empty() ? nullptr : buf.data(), buf.size());
  return StreamingFeedResultToHashMap(env, res);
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

  auto res = wrapper->feed(view.count > 0 ? view.data : nullptr, view.count);
  return StreamingFeedResultToHashMap(env, res);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_diarization_facade_SherpaOnnxDiarizationHelper_nativeFlushStreamingDiarization(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  StreamingLease wrapper = AcquireStreamingOrThrow(env, instanceId);
  if (!wrapper) return nullptr;
  return StreamingFeedResultToHashMap(env, wrapper->flush());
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
