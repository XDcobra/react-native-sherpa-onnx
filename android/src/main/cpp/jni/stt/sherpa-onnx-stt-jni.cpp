#include "stt/SttInitJsValue.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-init.h"
#include "sherpa-onnx-stt-model-options.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "OptionMap.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "ort/NativeRunGuard.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_coded.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "jni/offline_pcm_view.h"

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

#define STT_JNI_TAG "SherpaOnnx:stt"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, STT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, STT_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine; an offline run holds one for the whole run.
sherpaonnx::SoEngineRegistry<sherpaonnx::SttWrapper> g_stt;
using SttLease = sherpaonnx::SoEngineLease<sherpaonnx::SttWrapper>;

/** Throws the coded error of a failure (the STT code row); returns false then. */
bool ThrowIfFailed(JNIEnv* env, const sherpaonnx::SoInitError& error) {
  if (!error.failed()) return true;
  sherpaonnx::JniThrowCoded(env, sherpaonnx::kSttCodes.codeFor(error.kind), error.message);
  return false;
}

/** The lease of `instanceId`, or none after throwing STT_INVALID_ARGUMENT / STT_INSTANCE_NOT_FOUND. */
SttLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  const std::string id = JStringToUtf8(env, instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  SttLease lease = g_stt.acquire(id, &status);
  if (!lease) ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "STT", id));
  return lease;
}

[[nodiscard]] bool PutSttFailure(JNIEnv* env, jobject map, jmethodID mapPut,
                                 const sherpaonnx::SttNativeFailure& failure) {
  return sherpaonnx::PutBoolean(env, map, mapPut, "success", false) &&
         sherpaonnx::PutString(env, map, mapPut, "error", failure.message) &&
         (failure.code.empty() || sherpaonnx::PutString(env, map, mapPut, "errorCode", failure.code));
}

/** Reads one `modelOptions.<block>` map (an absent or empty block stays empty). */
bool ReadBlock(JNIEnv* env, const char* name, jobject map, sherpaonnx::OptionMap* out, std::string* error) {
  std::string blockError;
  if (sherpaonnx::JavaMapToOptionMap(env, map, out, &blockError)) return true;
  // A conversion error names its block, like the parse errors do ("modelOptions.<block>: ...").
  *error = std::string("modelOptions.") + name + ": " + blockError;
  return false;
}

/** The recognition result of an offline run as the Kotlin helper reads it. */
[[nodiscard]] bool PutRecognition(JNIEnv* env, jobject map, jmethodID mapPut,
                                  const sherpaonnx::SttRecognitionResult& result) {
  return sherpaonnx::PutBoolean(env, map, mapPut, "success", true) &&
         sherpaonnx::PutString(env, map, mapPut, "text", result.text) &&
         sherpaonnx::PutString(env, map, mapPut, "lang", result.lang) &&
         sherpaonnx::PutString(env, map, mapPut, "emotion", result.emotion) &&
         sherpaonnx::PutString(env, map, mapPut, "event", result.event) &&
         sherpaonnx::PutStringList(env, map, mapPut, "tokens", result.tokens) &&
         sherpaonnx::PutLongArray(env, map, mapPut, "timestampsUs", result.timestampsUs) &&
         sherpaonnx::PutLongArray(env, map, mapPut, "durationsUs", result.durationsUs);
}

}  // namespace

extern "C" {

// One call for the whole init. The instance id, the option maps (JavaMapToOptionMap) and the
// whole config (ResolveSttInit: envelope, rows, model options, detect / validate) are resolved
// first: a failure there leaves the old engine untouched. Then the registry re-inits the id (busy
// check, close, `quiesce.run()` stops the live pipeline, drain, release, load;
// common/init/SoEngineRegistry.h). Returns success with the model facts, or `code` (the STT code
// row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject whisperMap, jobject senseVoiceMap, jobject canaryMap, jobject funasrMap, jobject qwen3Map,
    jobject cohereMap, jobject quiesce) {
  using Config = sherpaonnx::SttEngineConfig;
  using Result = sherpaonnx::SttInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_stt, sherpaonnx::kSttCodes, "STT", STT_JNI_TAG, instanceId, options, modelPaths, quiesce,
      [&](const sherpaonnx::OptionMap& optionMap, const sherpaonnx::OptionMap& pathMap, Config* config) {
        sherpaonnx::SttModelOptionBlocks blocks;
        std::string convert;
        if (!(ReadBlock(env, "whisper", whisperMap, &blocks.whisper, &convert) &&
              ReadBlock(env, "senseVoice", senseVoiceMap, &blocks.senseVoice, &convert) &&
              ReadBlock(env, "canary", canaryMap, &blocks.canary, &convert) &&
              ReadBlock(env, "funasrNano", funasrMap, &blocks.funasrNano, &convert) &&
              ReadBlock(env, "qwen3Asr", qwen3Map, &blocks.qwen3Asr, &convert) &&
              ReadBlock(env, "cohereTranscribe", cohereMap, &blocks.cohereTranscribe, &convert))) {
          return sherpaonnx::SoInitError::Invalid("modelOptions", convert);
        }
        return sherpaonnx::ResolveSttInit(optionMap, pathMap, blocks, config);
      },
      [](sherpaonnx::SttWrapper& engine, const Config& config) { return engine.initialize(config); },
      [](const Result& r) { return sherpaonnx::SttLoadError(r); },
      [](const Config&, const Result& r) { return sherpaonnx::BuildSttInitJsValue(r); });
}

// The usable-engine check of an id (under a lease): throws STT_INVALID_ARGUMENT for a blank id and
// STT_INSTANCE_NOT_FOUND for an id without a usable engine; nothing else. It is the first step of
// every use, so the answer for the instance comes before any buffer check.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeTranscribeSamples(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  SttLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  bool complete = false;
  sherpaonnx::SttNativeFailure failure;
  const bool ok = sherpaonnx::GuardSttNativeRun(&failure, [&] {
    const auto pcm = CopyFloatArray(env, samples);
    if (env->ExceptionCheck()) return;
    const auto result = lease->transcribeSamples(
        pcm.empty() ? nullptr : pcm.data(), static_cast<int32_t>(pcm.size()),
        sampleRate);
    complete = PutRecognition(env, map, mapPut, result);
  });
  if (!ok) complete = PutSttFailure(env, map, mapPut, failure);
  return sherpaonnx::FinishMap(env, map, complete);
}

// The whole offline run under one lease: the buffer's samples, then the recognition.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeTranscribeFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jint startSample, jint endSampleExclusive) {
  SttLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kStt, bufferId, startSample, endSampleExclusive, &view)) {
    return nullptr;
  }
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  bool complete = false;
  sherpaonnx::SttNativeFailure failure;
  const bool ok = sherpaonnx::GuardSttNativeRun(&failure, [&] {
    const auto result = lease->transcribeSamples(
        view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
        view.sampleRate);
    complete = PutRecognition(env, map, mapPut, result);
  });
  if (!ok) complete = PutSttFailure(env, map, mapPut, failure);
  return sherpaonnx::FinishMap(env, map, complete);
}

// setConfig: the instance first (STT_INVALID_ARGUMENT for a blank id, STT_INSTANCE_NOT_FOUND
// without a usable engine, thrown), then the options are resolved (STT_INVALID_ARGUMENT for an
// invalid value, thrown) and applied under the lease; a failed apply (hotwords unsupported or
// invalid, a bad path) is returned as { success: false, error } for the bridge's STT_CONFIG_FAILED.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeSetConfig(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options) {
  SttLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  sherpaonnx::OptionMap optionMap;
  std::string convert;
  sherpaonnx::SttRuntimeConfigOptions opts;
  sherpaonnx::SoInitError error;
  if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
    error = sherpaonnx::SoInitError::Invalid("options", convert);
  } else {
    error = sherpaonnx::ResolveSttSetConfig(optionMap, &opts);
  }
  if (!ThrowIfFailed(env, error)) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  try {
    lease->setConfig(opts);
    return sherpaonnx::FinishMap(env, map, sherpaonnx::PutBoolean(env, map, mapPut, "success", true));
  } catch (const std::exception& e) {
    const bool complete = sherpaonnx::PutBoolean(env, map, mapPut, "success", false) &&
                          sherpaonnx::PutString(env, map, mapPut, "error", e.what());
    return sherpaonnx::FinishMap(env, map, complete);
  }
}

// Destroy, deferred-free: the id is gone at once (a new use is STT_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy. An unknown id is a no-op; throws
// STT_INVALID_ARGUMENT for a blank id.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_stt, sherpaonnx::kSttCodes, "STT", STT_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniShutdownAll(STT_JNI_TAG, g_stt);
}

}  // extern "C"
