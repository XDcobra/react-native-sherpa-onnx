#include "sherpa-onnx-audio-tagging-init.h"
#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "AudioTaggingJsValue.h"
#include "jni/jni_result.h"
#include "segmentbuffer/SegTypes.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_native_guard.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

using sherpaonnx::CopyFloatArray;

#define AT_JNI_TAG "SherpaOnnx:audioTagging"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, AT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, AT_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::AudioTaggingWrapper> g_audio_tagging;
using AtLease = sherpaonnx::SoEngineLease<sherpaonnx::AudioTaggingWrapper>;

using sherpaonnx::kAudioTaggingCodes;

AtLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_audio_tagging, kAudioTaggingCodes, "audio tagging", instanceId);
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
  if (!jkey) {
    env->DeleteLocalRef(boxed);
    return false;
  }
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

jobject TagResult(JNIEnv* env, const sherpaonnx::AudioTaggingComputeResult& result,
                  int32_t topK, int64_t durationUs, double elapsedMs) {
  return sherpaonnx::JniResult(env, [&] {
    if (!result.success) {
      return sherpaonnx::JniComputeFailure(result, kAudioTaggingCodes.outOfMemory,
                                           "AUDIO_TAGGING_TAG_FAILED");
    }
    auto out = sherpaonnx::BuildAudioTaggingJsValue(result.events, topK, durationUs, elapsedMs);
    out.Set("success", so::Value::Bool(true));
    return out;
  });
}

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops the live pipeline. Returns success with the model facts (the model type and the resolved
// default topK), or `code` (the audio tagging code row) and `error`, with the provider fields
// either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths, jobject quiesce) {
  using Config = sherpaonnx::AudioTaggingEngineConfig;
  using Result = sherpaonnx::AudioTaggingInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_audio_tagging, kAudioTaggingCodes, "audio tagging", AT_JNI_TAG, instanceId, options, modelPaths,
      quiesce, sherpaonnx::ResolveAudioTaggingInit,
      [](sherpaonnx::AudioTaggingWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::AudioTaggingLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config& config, const Result&) {
        sherpaonnx::PutString(e, map, put, "modelType", config.modelType);
        PutInt(e, map, put, "topK", config.topK);
        sherpaonnx::JniPutDetectedModels(e, map, put, config.detectedModels);
      });
}

// The instance first: throws coded AUDIO_TAGGING_INVALID_ARGUMENT / AUDIO_TAGGING_INSTANCE_NOT_FOUND
// when the id has no usable engine, so the check and the answer are one call. It reports no engine
// facts: the effective topK comes with every compute result, read under that call's own lease.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeCompute(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate, jint topK) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole call.
  AtLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  const auto pcm = CopyFloatArray(env, samples);
  std::optional<int32_t> topKOpt;
  if (topK > 0) {
    topKOpt = topK;
  }
  const auto result = inst->compute(pcm.data(), static_cast<int32_t>(pcm.size()),
                                    sampleRate, topKOpt);
  return TagResult(env, result, topKOpt.value_or(inst->defaultTopK()), 0, 0);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeComputeFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jboolean hasRange, jdouble startSample, jdouble endSample, jint topK) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole run: the
  // buffer read and the compute call.
  AtLease inst = AcquireOrThrow(env, instanceId);
  if (!inst) return nullptr;

  std::optional<int32_t> topKOpt;
  if (topK > 0) {
    topKOpt = topK;
  }

  PaOfflineSampleView view;
  bool rangeEmpty = false;
  // The coded failure of the buffer itself (missing, file changed). The range is clamped in C++.
  if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kAudioTagging, bufferId, hasRange, startSample,
                                          endSample, &view, &rangeEmpty)) {
    return nullptr;
  }

  const auto top = topKOpt.value_or(inst->defaultTopK());
  if (rangeEmpty) {
    sherpaonnx::AudioTaggingComputeResult empty;
    empty.success = true;
    return TagResult(env, empty, top, 0, 0);
  }
  const auto start = std::chrono::steady_clock::now();
  const auto result = inst->compute(view.count > 0 ? view.data : nullptr,
                                    static_cast<int32_t>(view.count), view.sampleRate, topKOpt);
  const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
  return TagResult(env, result, top, seg_frames_to_us(view.count, view.sampleRate), elapsed.count());
}

// Destroy, deferred-free: the id is gone at once (a new use is AUDIO_TAGGING_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_audio_tagging, kAudioTaggingCodes, "audio tagging", AT_JNI_TAG, instanceId,
                              quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audiotagging_facade_SherpaOnnxAudioTaggingHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniShutdownAll(AT_JNI_TAG, g_audio_tagging);
}

}  // extern "C"
