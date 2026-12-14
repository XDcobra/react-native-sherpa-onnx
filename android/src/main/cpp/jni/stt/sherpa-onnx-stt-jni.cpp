#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-init.h"
#include "sherpa-onnx-stt-model-options.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_coded.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <memory>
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

void PutSttFailure(JNIEnv* env, jobject map, jmethodID mapPut,
                   const sherpaonnx::SttNativeFailure& failure) {
  sherpaonnx::PutBoolean(env, map, mapPut, "success", false);
  sherpaonnx::PutString(env, map, mapPut, "error", failure.message);
  if (!failure.code.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode", failure.code);
  }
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

/** Reads one `modelOptions.<block>` map (an absent or empty block stays empty). */
bool ReadBlock(JNIEnv* env, const char* name, jobject map, sherpaonnx::OptionMap* out, std::string* error) {
  std::string blockError;
  if (sherpaonnx::JavaMapToOptionMap(env, map, out, &blockError)) return true;
  // A conversion error names its block, like the parse errors do ("modelOptions.<block>: ...").
  *error = std::string("modelOptions.") + name + ": " + blockError;
  return false;
}

jobject DetectedModelList(JNIEnv* env, const std::vector<sherpaonnx::DetectedModel>& models) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID init = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID add = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject list = (init && add) ? env->NewObject(listClass, init) : nullptr;
  env->DeleteLocalRef(listClass);
  if (!list) return nullptr;
  for (const auto& model : models) {
    jmethodID put = nullptr;
    jobject entry = NewHashMap(env, &put);
    if (!entry) continue;
    sherpaonnx::PutString(env, entry, put, "type", model.type);
    sherpaonnx::PutString(env, entry, put, "modelDir", model.modelDir);
    env->CallBooleanMethod(list, add, entry);
    env->DeleteLocalRef(entry);
  }
  return list;
}

/** The recognition result of an offline run as the Kotlin helper reads it. */
void PutRecognition(JNIEnv* env, jobject map, jmethodID mapPut, const sherpaonnx::SttRecognitionResult& result) {
  sherpaonnx::PutBoolean(env, map, mapPut, "success", true);
  sherpaonnx::PutString(env, map, mapPut, "text", result.text);
  sherpaonnx::PutString(env, map, mapPut, "lang", result.lang);
  sherpaonnx::PutString(env, map, mapPut, "emotion", result.emotion);
  sherpaonnx::PutString(env, map, mapPut, "event", result.event);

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
  const auto putLongs = [&](const char* name, const std::vector<int64_t>& values) {
    jlongArray arr = env->NewLongArray(static_cast<jsize>(values.size()));
    if (!arr) return;
    if (!values.empty()) {
      env->SetLongArrayRegion(arr, 0, static_cast<jsize>(values.size()),
                              reinterpret_cast<const jlong*>(values.data()));
    }
    jstring key = env->NewStringUTF(name);
    env->CallObjectMethod(map, mapPut, key, arr);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(arr);
  };
  putLongs("timestampsUs", result.timestampsUs);
  putLongs("durationsUs", result.durationsUs);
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
  const std::string id = JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  sherpaonnx::SttEngineConfig config;
  sherpaonnx::SttInitializeResult load;
  if (!error.failed()) {
    sherpaonnx::OptionMap optionMap;
    sherpaonnx::OptionMap pathMap;
    sherpaonnx::SttModelOptionBlocks blocks;
    std::string convert;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("options", convert);
    } else if (!sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("modelPaths", convert);
    } else if (!(ReadBlock(env, "whisper", whisperMap, &blocks.whisper, &convert) &&
                 ReadBlock(env, "senseVoice", senseVoiceMap, &blocks.senseVoice, &convert) &&
                 ReadBlock(env, "canary", canaryMap, &blocks.canary, &convert) &&
                 ReadBlock(env, "funasrNano", funasrMap, &blocks.funasrNano, &convert) &&
                 ReadBlock(env, "qwen3Asr", qwen3Map, &blocks.qwen3Asr, &convert) &&
                 ReadBlock(env, "cohereTranscribe", cohereMap, &blocks.cohereTranscribe, &convert))) {
      error = sherpaonnx::SoInitError::Invalid("modelOptions", convert);
    } else {
      error = sherpaonnx::ResolveSttInit(optionMap, pathMap, blocks, &config);
    }
  }
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = g_stt.reinit(
        id,
        [&](sherpaonnx::SttWrapper& engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { sherpaonnx::JniRunRunnable(env, quiesce); });
    error = sherpaonnx::SoRegistryError(status, "STT", id, sherpaonnx::SttLoadError(load));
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
    return map;
  }
  sherpaonnx::PutString(env, map, mapPut, "modelType", load.modelType);
  sherpaonnx::PutString(env, map, mapPut, "decodingMethod", load.decodingMethod);
  jobject models = DetectedModelList(env, load.detectedModels);
  if (models) {
    jstring key = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, key, models);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(models);
  }
  return map;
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
  sherpaonnx::SttNativeFailure failure;
  const bool ok = sherpaonnx::GuardSttNativeRun(&failure, [&] {
    const auto pcm = CopyFloatArray(env, samples);
    const auto result = lease->transcribeSamples(
        pcm.empty() ? nullptr : pcm.data(), static_cast<int32_t>(pcm.size()),
        sampleRate);
    PutRecognition(env, map, mapPut, result);
  });
  if (!ok) PutSttFailure(env, map, mapPut, failure);
  return map;
}

// The whole offline run under one lease: the buffer's samples, then the recognition.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeTranscribeFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jint startSample, jint endSampleExclusive) {
  SttLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kStt, bufferId, startSample, endSampleExclusive, &view)) {
    return nullptr;
  }
  sherpaonnx::SttNativeFailure failure;
  const bool ok = sherpaonnx::GuardSttNativeRun(&failure, [&] {
    const auto result = lease->transcribeSamples(
        view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
        view.sampleRate);
    PutRecognition(env, map, mapPut, result);
  });
  if (!ok) PutSttFailure(env, map, mapPut, failure);
  return map;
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
    sherpaonnx::PutBoolean(env, map, mapPut, "success", true);
  } catch (const std::exception& e) {
    sherpaonnx::PutBoolean(env, map, mapPut, "success", false);
    sherpaonnx::PutString(env, map, mapPut, "error", e.what());
  }
  return map;
}

// Destroy: the registry closes the id, `quiesce.run()` stops its live pipeline, the uses drain,
// the engine is released and the id dropped (an uninitialized id too). An unknown id is a no-op;
// throws STT_INVALID_ARGUMENT for a blank id and STT_INSTANCE_BUSY when an init of the id runs or
// a use did not end in time (the engine stays usable then).
JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  const std::string id = JStringToUtf8(env, instanceId);
  const sherpaonnx::SoRegistryStatus status =
      g_stt.remove(id, [&] { sherpaonnx::JniRunRunnable(env, quiesce); });
  if (status == sherpaonnx::SoRegistryStatus::kOk) LOGI("nativeUnload id=%s", id.c_str());
  if (status == sherpaonnx::SoRegistryStatus::kNotFound) return;
  ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "STT", id));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxSttHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_stt.removeAll();
  LOGI("nativeShutdownAll removed=%zu", removed);
}

}  // extern "C"
