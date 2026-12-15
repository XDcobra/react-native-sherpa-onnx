#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-enhancement-init.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_native_guard.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;

#define ENH_JNI_TAG "SherpaOnnxEnhancementJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, ENH_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine. One registry per engine kind: an offline and a
// streaming instance can exist under the same id, so every call that belongs to one kind (a
// streaming pipeline's rate, its frame shift, its runs) leases from that kind's registry, and only
// the calls the public API makes for either kind (getSampleRate, setVoiceSample) look at both.
sherpaonnx::SoEngineRegistry<sherpaonnx::EnhancementWrapper> g_offline;
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlineEnhancementWrapper> g_online;
using OfflineLease = sherpaonnx::SoEngineLease<sherpaonnx::EnhancementWrapper>;
using OnlineLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper>;

using sherpaonnx::kEnhancementCodes;

using sherpaonnx::PutInt;

template <class Engine>
sherpaonnx::SoEngineLease<Engine> AcquireOrThrow(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry,
                                                 jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, registry, kEnhancementCodes, "enhancement", instanceId);
}

/**
 * A lease on the offline engine of `instanceId`, else on the online one (an id is one of them);
 * a coded throw (ENHANCEMENT_INVALID_ARGUMENT / ENHANCEMENT_INSTANCE_NOT_FOUND) when it is neither.
 */
bool AcquireEitherOrThrow(JNIEnv* env, jstring instanceId, OfflineLease* offline, OnlineLease* online) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(id); invalid.failed()) {
    sherpaonnx::JniThrowIfInitFailed(env, kEnhancementCodes, invalid);
    return false;
  }
  *offline = g_offline.acquire(id);
  if (*offline) return true;
  *online = g_online.acquire(id);
  if (*online) return true;
  sherpaonnx::JniThrowIfInitFailed(
      env, kEnhancementCodes,
      sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "enhancement", id));
  return false;
}

/** The whole init of an engine (see jni/jni_engine_registry.h); the facts of a success: model type, rates, detected models. */
template <class Engine>
jobject InitializeEngine(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry, jstring instanceId,
                         jobject options, jobject modelPaths, jobject quiesce) {
  using Config = sherpaonnx::EnhancementEngineConfig;
  using Result = sherpaonnx::EnhancementInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, registry, kEnhancementCodes, "enhancement", ENH_JNI_TAG, instanceId, options, modelPaths, quiesce,
      sherpaonnx::ResolveEnhancementInit,
      [](Engine& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::EnhancementLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config&, const Result& r) {
        sherpaonnx::PutString(e, map, put, "modelType", r.modelType);
        if (r.sampleRate > 0) PutInt(e, map, put, "sampleRate", r.sampleRate);
        if (r.frameShiftInSamples > 0) PutInt(e, map, put, "frameShiftInSamples", r.frameShiftInSamples);
        sherpaonnx::JniPutDetectedModels(e, map, put, r.detectedModels);
      });
}

jobject AudioResultToJava(JNIEnv* env, const sherpaonnx::EnhancedAudioResult& audio) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  if (!audio.error.empty()) {
    sherpaonnx::PutBoolean(env, map, mapPut, "success", false);
    sherpaonnx::PutString(env, map, mapPut, "error", audio.error);
    if (!audio.errorCode.empty()) {
      sherpaonnx::PutString(env, map, mapPut, "errorCode", audio.errorCode);
    }
    if (audio.outOfMemory) {
      sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
    }
    return map;
  }
  sherpaonnx::PutBoolean(env, map, mapPut, "success", true);
  if (audio.sampleRate > 0) {
    PutInt(env, map, mapPut, "sampleRate", audio.sampleRate);
  }
  jfloatArray samples = env->NewFloatArray(static_cast<jsize>(audio.samples.size()));
  if (samples) {
    if (!audio.samples.empty()) {
      env->SetFloatArrayRegion(samples, 0, static_cast<jsize>(audio.samples.size()),
                               audio.samples.data());
    }
    jstring key = env->NewStringUTF("samples");
    env->CallObjectMethod(map, mapPut, key, samples);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(samples);
  }
  return map;
}

/** The result map of a voice sample: success, or the failure kind and the provider code. */
jobject VoiceSampleResultToJava(JNIEnv* env, const sherpaonnx::SetVoiceSampleResult& result) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  if (!result.error.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  }
  if (!result.errorCode.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode", result.errorCode);
  }
  if (result.engineFailed) {
    sherpaonnx::PutBoolean(env, map, mapPut, "engineFailed", true);
  }
  if (result.outOfMemory) {
    sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
  }
  return map;
}

}  // namespace

extern "C" {

// One call for the whole init of the offline / streaming engine (jni/jni_engine_registry.h): the
// options are resolved first (a failure leaves the old engine untouched), then the registry
// re-inits the id and `quiesce.run()` stops the live pipeline. Returns success with the model
// facts, or `code` (the enhancement code row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeInitializeOffline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  return InitializeEngine(env, g_offline, instanceId, options, modelPaths, quiesce);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeInitializeOnline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  return InitializeEngine(env, g_online, instanceId, options, modelPaths, quiesce);
}

// The usable-engine check of an id (under a lease): throws ENHANCEMENT_INVALID_ARGUMENT for a blank
// id and ENHANCEMENT_INSTANCE_NOT_FOUND for an id without a usable engine; nothing else. It is the
// first step of every use, so the answer for the instance comes before any buffer check.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeCheckOffline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, g_offline, instanceId);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeCheckOnline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, g_online, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeSetVoiceSample(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  OfflineLease offline;
  OnlineLease online;
  if (!AcquireEitherOrThrow(env, instanceId, &offline, &online)) return nullptr;
  const std::vector<float> pcm = CopyFloatArray(env, samples);
  return VoiceSampleResultToJava(
      env, offline ? offline->setVoiceSample(pcm, sampleRate) : online->setVoiceSample(pcm, sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeSetVoiceSampleFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId) {
  OfflineLease offline;
  OnlineLease online;
  // The instance first, then the buffer.
  if (!AcquireEitherOrThrow(env, instanceId, &offline, &online)) return nullptr;
  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kEnhancement, bufferId, -1, -1, &view)) {
    return nullptr;
  }
  const float* data = view.count > 0 ? view.data : nullptr;
  const int32_t count = static_cast<int32_t>(view.count);
  return VoiceSampleResultToJava(env, offline ? offline->setVoiceSample(data, count, view.sampleRate)
                                               : online->setVoiceSample(data, count, view.sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeOfflineRun(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  OfflineLease inst = AcquireOrThrow(env, g_offline, instanceId);
  if (!inst) return nullptr;
  return AudioResultToJava(env, inst->runSamples(CopyFloatArray(env, samples), sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeOfflineRunFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId) {
  OfflineLease inst = AcquireOrThrow(env, g_offline, instanceId);
  if (!inst) return nullptr;
  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kEnhancement, bufferId, -1, -1, &view)) {
    return nullptr;
  }
  return AudioResultToJava(
      env, inst->runSamples(view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
                            view.sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeOnlineRun(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  OnlineLease inst = AcquireOrThrow(env, g_online, instanceId);
  if (!inst) return nullptr;
  return AudioResultToJava(env, inst->runSamples(CopyFloatArray(env, samples), sampleRate));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeOnlineFlush(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OnlineLease inst = AcquireOrThrow(env, g_online, instanceId);
  if (!inst) return nullptr;
  return AudioResultToJava(env, inst->flush());
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeOnlineReset(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OnlineLease inst = AcquireOrThrow(env, g_online, instanceId);
  if (inst) inst->reset();
}

// The model rate of an offline or (when there is no offline one) a streaming engine; throws coded
// when the id is neither. A streaming pipeline reads its rate through nativeGetOnlineSampleRate.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeGetSampleRate(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OfflineLease offline;
  OnlineLease online;
  if (!AcquireEitherOrThrow(env, instanceId, &offline, &online)) return 0;
  return offline ? offline->getSampleRate() : online->getSampleRate();
}

// The model rate of the streaming engine of the id, leased from the streaming registry.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeGetOnlineSampleRate(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OnlineLease inst = AcquireOrThrow(env, g_online, instanceId);
  if (!inst) return 0;
  return inst->getSampleRate();
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeGetFrameShift(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  OnlineLease inst = AcquireOrThrow(env, g_online, instanceId);
  if (!inst) return 0;
  return inst->getFrameShiftInSamples();
}

// Destroy, deferred-free: the id is gone at once (a new use is ENHANCEMENT_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeUnloadOffline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_offline, kEnhancementCodes, "enhancement", ENH_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeUnloadOnline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_online, kEnhancementCodes, "enhancement", ENH_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_enhancement_facade_SherpaOnnxEnhancementHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t offline = g_offline.removeAll();
  const size_t online = g_online.removeAll();
  LOGI("nativeShutdownAll offline=%zu online=%zu", offline, online);
}

}  // extern "C"
