#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-language-id-init.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "SlidJsValue.h"
#include "jni/jni_result.h"
#include "segmentbuffer/SegTypes.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_coded.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_native_guard.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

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

so::Value ComputeFailure(const sherpaonnx::SlidComputeResult& result) {
  return sherpaonnx::JniComputeFailure(result, kLanguageIdCodes.outOfMemory, "LANGUAGE_ID_IDENTIFY_FAILED");
}

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops the live pipeline. Returns provider fields on success or the coded failure with its report.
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
      [](const Config&, const Result& r) {
        return sherpaonnx::BuildSlidInitJsValue(r);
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

  const auto pcm = CopyFloatArray(env, samples);
  const auto result =
      inst->compute(pcm.data(), static_cast<int32_t>(pcm.size()), sampleRate);
  return sherpaonnx::JniResult(env, [&] {
    if (!result.success) return ComputeFailure(result);
    auto out = so::Value::MakeMap();
    out.Set("success", so::Value::Bool(true));
    out.Set("lang", so::Value::String(result.lang));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeComputeFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jboolean hasRange, jdouble startSample, jdouble endSample) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole run: the
  // buffer read and the compute call.
  SlidLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  PaOfflineSampleView view;
  bool rangeEmpty = false;
  // The coded failure of the buffer itself (missing, file changed). The range is clamped in C++.
  if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kLanguageId, bufferId, hasRange, startSample,
                                          endSample, &view, &rangeEmpty)) {
    return nullptr;
  }

  const auto start = std::chrono::steady_clock::now();
  sherpaonnx::SlidComputeResult result;
  if (rangeEmpty) {
    result.success = true;
  } else {
    result = inst->compute(view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
                           view.sampleRate);
  }
  const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
  return sherpaonnx::JniResult(env, [&] {
    if (!result.success) return ComputeFailure(result);
    auto out = sherpaonnx::BuildSlidIdentifyJsValue(
        result.lang, seg_frames_to_us(rangeEmpty ? 0 : view.count, view.sampleRate),
        rangeEmpty ? 0 : elapsed.count());
    out.Set("success", so::Value::Bool(true));
    return out;
  });
}

// The label run of the offline segments: ONE lease for all spans (like iOS), so a destroy or re-init
// never lands between two spans and a run never labels half of its spans on one engine and half on
// another. A failed span rejects the whole run. No compute for an empty span.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_slid_facade_SherpaOnnxLanguageIdHelper_nativeComputeSpansFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId, jintArray starts,
    jintArray ends, jlongArray durations) {
  SlidLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;
  const jsize count = starts ? env->GetArrayLength(starts) : 0;
  if (env->ExceptionCheck()) return nullptr;
  const jsize endCount = ends ? env->GetArrayLength(ends) : 0;
  if (env->ExceptionCheck()) return nullptr;
  const jsize durationCount = durations ? env->GetArrayLength(durations) : 0;
  if (env->ExceptionCheck()) return nullptr;
  if (!starts || !ends || !durations || endCount != count || durationCount != count) {
    sherpaonnx::JniThrowCoded(env, kLanguageIdCodes.invalidArgument,
                             "starts, ends and durations must have the same length");
    return nullptr;
  }
  return sherpaonnx::JniResult(env, "Language identification", [&]() -> so::Value {
    std::vector<jint> startValues(count), endValues(count);
    std::vector<jlong> durationValues(count);
    if (count > 0) {
      env->GetIntArrayRegion(starts, 0, count, startValues.data());
      if (env->ExceptionCheck()) return {};
      env->GetIntArrayRegion(ends, 0, count, endValues.data());
      if (env->ExceptionCheck()) return {};
      env->GetLongArrayRegion(durations, 0, count, durationValues.data());
      if (env->ExceptionCheck()) return {};
    }
    std::vector<sherpaonnx::SlidLabel> labels;
    labels.reserve(count);
    int sampleRate = 0;
    for (jsize i = 0; i < count; ++i) {
      PaOfflineSampleView view;
      bool rangeEmpty = false;
      if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kLanguageId, bufferId, JNI_TRUE,
                                              startValues[i], endValues[i], &view, &rangeEmpty)) {
        return {};
      }
      sampleRate = view.sampleRate;
      std::string lang;
      if (!rangeEmpty) {
        const auto result = inst->compute(view.count > 0 ? view.data : nullptr,
                                          static_cast<int32_t>(view.count), sampleRate);
        if (!result.success) return ComputeFailure(result);
        lang = result.lang;
      }
      labels.push_back({startValues[i], endValues[i], durationValues[i], std::move(lang)});
    }
    auto out = sherpaonnx::BuildSlidLabelsJsValue(labels, sampleRate);
    out.Set("success", so::Value::Bool(true));
    return out;
  });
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
  sherpaonnx::JniShutdownAll(SLID_JNI_TAG, g_slid);
}

}  // extern "C"
