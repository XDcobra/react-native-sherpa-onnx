#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-language-id-init.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_native_guard.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <memory>
#include <string>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;

#define SLID_JNI_TAG "SherpaOnnx:slid"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, SLID_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, SLID_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::SpokenLanguageIdWrapper> g_slid;
using SlidLease = sherpaonnx::SoEngineLease<sherpaonnx::SpokenLanguageIdWrapper>;

using sherpaonnx::kLanguageIdCodes;

SlidLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_slid, kLanguageIdCodes, "language identification", instanceId);
}

/** The result map of a compute call (success, lang, error and the codes of a failure). */
void PutComputeResult(JNIEnv* env, jobject map, jmethodID mapPut, const sherpaonnx::SlidComputeResult& result) {
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  sherpaonnx::PutString(env, map, mapPut, "lang", result.lang);
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  if (!result.success) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode",
                          result.outOfMemory ? std::string("LANGUAGE_ID_OUT_OF_MEMORY")
                          : result.errorCode.empty() ? std::string("LANGUAGE_ID_IDENTIFY_FAILED")
                                                     : result.errorCode);
    if (result.outOfMemory) {
      sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
    }
  }
}

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops the live pipeline. Returns success with the model facts, or `code` (the language id code
// row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  using Config = sherpaonnx::LanguageIdEngineConfig;
  using Result = sherpaonnx::SlidInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_slid, kLanguageIdCodes, "language identification", SLID_JNI_TAG, instanceId, options, modelPaths,
      quiesce, sherpaonnx::ResolveLanguageIdInit,
      [](sherpaonnx::SpokenLanguageIdWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::LanguageIdLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config& config, const Result&) {
        sherpaonnx::PutString(e, map, put, "modelType", config.modelType);
        sherpaonnx::JniPutDetectedModels(e, map, put, config.detectedModels);
      });
}

// Throws coded LANGUAGE_ID_INVALID_ARGUMENT / LANGUAGE_ID_INSTANCE_NOT_FOUND when the id has no
// usable engine, so the check and the answer are one call.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeCompute(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole call.
  SlidLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  const auto pcm = CopyFloatArray(env, samples);
  const auto result =
      inst->compute(pcm.data(), static_cast<int32_t>(pcm.size()), sampleRate);
  PutComputeResult(env, map, mapPut, result);
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeComputeFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jboolean hasRange, jdouble startSample, jdouble endSample) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole run: the
  // buffer read and the compute call.
  SlidLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  PaOfflineSampleView view;
  bool rangeEmpty = false;
  // The coded failure of the buffer itself (missing, file changed). The range is clamped in C++.
  if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kLanguageId, bufferId, hasRange, startSample,
                                          endSample, &view, &rangeEmpty)) {
    return nullptr;
  }

  // The frames the compute ran on and their rate: the caller derives the audio duration from them.
  sherpaonnx::PutInt(env, map, mapPut, "frameCount", static_cast<jint>(rangeEmpty ? 0 : view.count));
  sherpaonnx::PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(view.sampleRate));
  if (rangeEmpty) {
    // A range without a sample: no language, no compute.
    sherpaonnx::SlidComputeResult empty;
    empty.success = true;
    PutComputeResult(env, map, mapPut, empty);
    return map;
  }

  const auto result = inst->compute(
      view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
      view.sampleRate);
  PutComputeResult(env, map, mapPut, result);
  return map;
}

// The label run of the offline segments: ONE lease for all spans (like iOS), so a destroy or re-init
// never lands between two spans and a run never labels half of its spans on one engine and half on
// another. `starts` / `ends` are the sample ranges (end exclusive); the result is a list with one
// compute map per span, in order. A failed span ends the loop: its failure map is the last entry.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeComputeSpansFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId, jintArray starts, jintArray ends) {
  SlidLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  const jsize count = starts != nullptr ? env->GetArrayLength(starts) : 0;
  if (ends == nullptr || env->GetArrayLength(ends) != count) {
    sherpaonnx::JniThrowCoded(env, kLanguageIdCodes.invalidArgument, "starts and ends must have the same length");
    return nullptr;
  }
  std::vector<jint> startValues(static_cast<size_t>(count));
  std::vector<jint> endValues(static_cast<size_t>(count));
  if (count > 0) {
    env->GetIntArrayRegion(starts, 0, count, startValues.data());
    env->GetIntArrayRegion(ends, 0, count, endValues.data());
  }

  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject list = env->NewObject(listClass, listInit);
  env->DeleteLocalRef(listClass);
  if (!list) return nullptr;

  for (jsize i = 0; i < count; ++i) {
    PaOfflineSampleView view;
    bool rangeEmpty = false;
    // The coded failure of the buffer itself (missing, file changed). Every span is clamped in C++
    // (so_clamp_sample_range) against the buffer, like the single-range run.
    if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kLanguageId, bufferId, JNI_TRUE,
                                            static_cast<jdouble>(startValues[i]),
                                            static_cast<jdouble>(endValues[i]), &view, &rangeEmpty)) {
      env->DeleteLocalRef(list);
      return nullptr;
    }
    sherpaonnx::SlidComputeResult result;
    if (rangeEmpty) {
      // A span without a sample (past the end of the buffer): no language, no compute.
      result.success = true;
    } else {
      result = inst->compute(view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
                             view.sampleRate);
    }
    jmethodID mapPut = nullptr;
    jobject map = NewHashMap(env, &mapPut);
    if (!map) {
      env->DeleteLocalRef(list);
      return nullptr;
    }
    // The rate of the buffer: the caller converts the span samples to time with it.
    sherpaonnx::PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(view.sampleRate));
    PutComputeResult(env, map, mapPut, result);
    env->CallBooleanMethod(list, listAdd, map);
    env->DeleteLocalRef(map);
    if (!result.success) break;
  }
  return list;
}

// Destroy, deferred-free: the id is gone at once (a new use is LANGUAGE_ID_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_slid, kLanguageIdCodes, "language identification", SLID_JNI_TAG, instanceId,
                              quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_slid.removeAll();
  LOGI("nativeShutdownAll removed=%zu", removed);
}

}  // extern "C"
