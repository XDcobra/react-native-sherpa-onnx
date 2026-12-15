#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-punctuation-init.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "TextRegistry.h"

#include "jni/jni_native_guard.h"

#include <android/log.h>
#include <jni.h>
#include "jni/jni_coded.h"

#include <memory>
#include <string>
#include "jni/jni_common.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;

#define PUNCT_JNI_TAG "SherpaOnnx:punctuation"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, PUNCT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, PUNCT_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine. One registry per engine, so an offline and a
// streaming instance of the same id never collide.
sherpaonnx::SoEngineRegistry<sherpaonnx::OfflinePunctuationWrapper> g_punct_offline;
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlinePunctuationWrapper> g_punct_online;
using OfflineLease = sherpaonnx::SoEngineLease<sherpaonnx::OfflinePunctuationWrapper>;
using OnlineLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlinePunctuationWrapper>;

/** Throws the coded error of a failure (the punctuation code row); returns false then. */
bool ThrowIfFailed(JNIEnv* env, const sherpaonnx::SoInitError& error) {
  if (!error.failed()) return true;
  sherpaonnx::JniThrowCoded(env, sherpaonnx::kPunctuationCodes.codeFor(error.kind), error.message);
  return false;
}

/** The lease of `instanceId`, or none after throwing PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND. */
template <class Engine>
sherpaonnx::SoEngineLease<Engine> AcquireOrThrow(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry,
                                                 jstring instanceId) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  sherpaonnx::SoEngineLease<Engine> lease = registry.acquire(id, &status);
  if (!lease) ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "punctuation", id));
  return lease;
}

/**
 * One call for the whole init of an engine. The instance id, the option maps (JavaMapToOptionMap)
 * and the whole config (`resolve`: envelope, rows, kind, detect or validate) are resolved first: a
 * failure there leaves the old engine untouched. Then the registry re-inits the id (busy check,
 * close, `quiesce.run()` stops the live pipeline, drain, release, load; common/init/SoEngineRegistry.h).
 * Returns success with the model facts, or `code` (the punctuation code row) and `error`, with the
 * provider fields either way.
 */
template <class Config, class Engine, class Resolve>
jobject InitializeEngine(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry, jstring instanceId,
                         jobject options, jobject modelPaths, jobject quiesce, Resolve&& resolve) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  Config config;
  sherpaonnx::PunctuationInitializeResult load;
  if (!error.failed()) {
    sherpaonnx::OptionMap optionMap;
    sherpaonnx::OptionMap pathMap;
    std::string convert;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("options", convert);
    } else if (!sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("modelPaths", convert);
    } else {
      error = resolve(optionMap, pathMap, &config);
    }
  }
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = registry.reinit(
        id,
        [&](Engine& engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { sherpaonnx::JniRunRunnable(env, quiesce); });
    error = sherpaonnx::SoRegistryError(status, "punctuation", id, sherpaonnx::PunctuationLoadError(load));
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
    sherpaonnx::PutString(env, map, mapPut, "code", sherpaonnx::kPunctuationCodes.codeFor(error.kind));
    sherpaonnx::PutString(env, map, mapPut, "error", error.message);
    return map;
  }
  sherpaonnx::PutString(env, map, mapPut, "modelType", config.modelType);
  if (jobject models = sherpaonnx::BuildDetectedModelsList(env, config.detectedModels)) {
    jstring key = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, key, models);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(models);
  }
  return map;
}

/** Destroy, deferred-free: an unknown id is a no-op; throws PUNCTUATION_INVALID_ARGUMENT for a blank id. */
template <class Engine>
void UnloadEngine(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry, jstring instanceId, jobject quiesce) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  const sherpaonnx::SoRegistryStatus status =
      registry.remove(id, [&] { sherpaonnx::JniRunRunnable(env, quiesce); });
  if (status == sherpaonnx::SoRegistryStatus::kOk) LOGI("nativeUnload id=%s", id.c_str());
  if (status == sherpaonnx::SoRegistryStatus::kNotFound) return;
  ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "punctuation", id));
}

/** The result map of an engine run: success, text, the failure kind and the provider code (and the language of a buffer). */
jobject RunResultMap(JNIEnv* env, const sherpaonnx::PunctuationAddResult& result, const char* lang = nullptr) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  if (!result.errorCode.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode", result.errorCode);
  }
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  if (result.outOfMemory) {
    sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
  }
  sherpaonnx::PutString(env, map, mapPut, "text", result.text);
  if (lang != nullptr) sherpaonnx::PutString(env, map, mapPut, "lang", lang);
  return map;
}

std::string JavaToLowercaseUtf8(JNIEnv* env, const std::string& utf8) {
  if (utf8.empty() || env == nullptr) return utf8;
  jbyteArray bytes = env->NewByteArray(static_cast<jsize>(utf8.size()));
  if (!bytes) return utf8;
  env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(utf8.size()),
                          reinterpret_cast<const jbyte*>(utf8.data()));
  jclass charsetClass = env->FindClass("java/nio/charset/StandardCharsets");
  jclass stringClass = env->FindClass("java/lang/String");
  if (!charsetClass || !stringClass) {
    env->DeleteLocalRef(bytes);
    return utf8;
  }
  jfieldID utf8Field =
      env->GetStaticFieldID(charsetClass, "UTF_8", "Ljava/nio/charset/Charset;");
  jmethodID ctor =
      env->GetMethodID(stringClass, "<init>", "([BLjava/nio/charset/Charset;)V");
  jmethodID toLower =
      env->GetMethodID(stringClass, "toLowerCase", "()Ljava/lang/String;");
  jmethodID getBytes =
      env->GetMethodID(stringClass, "getBytes", "(Ljava/nio/charset/Charset;)[B");
  if (!utf8Field || !ctor || !toLower || !getBytes) {
    env->DeleteLocalRef(bytes);
    return utf8;
  }
  jobject charset = env->GetStaticObjectField(charsetClass, utf8Field);
  jobject jstr = env->NewObject(stringClass, ctor, bytes, charset);
  env->DeleteLocalRef(bytes);
  if (!jstr) return utf8;
  jobject lower = env->CallObjectMethod(jstr, toLower);
  env->DeleteLocalRef(jstr);
  if (!lower) return utf8;
  auto lowerBytes =
      static_cast<jbyteArray>(env->CallObjectMethod(lower, getBytes, charset));
  env->DeleteLocalRef(lower);
  if (!lowerBytes) return utf8;
  const jsize n = env->GetArrayLength(lowerBytes);
  std::string out(static_cast<size_t>(n), '\0');
  if (n > 0) {
    env->GetByteArrayRegion(lowerBytes, 0, n, reinterpret_cast<jbyte*>(&out[0]));
  }
  env->DeleteLocalRef(lowerBytes);
  return out;
}

}  // namespace

extern "C" {

/** C ABI used by shared SegEngine (matches iOS punctuation bridge). */
bool sherpaonnx_punct_offline_add_punctuation_if_exists(const std::string &instanceId,
                                                        const std::string &text,
                                                        std::string *outText) {
  OfflineLease inst = g_punct_offline.acquire(instanceId);
  if (!inst) return false;
  const auto result = inst->addPunctuation(text);
  if (!result.success) return false;
  if (outText) *outText = result.text;
  return true;
}

bool sherpaonnx_punct_online_add_punctuation_if_exists(const std::string &instanceId,
                                                       const std::string &text,
                                                       std::string *outText) {
  OnlineLease inst = g_punct_online.acquire(instanceId);
  if (!inst) return false;
  const auto result = inst->addPunctuation(text);
  if (!result.success) return false;
  if (outText) *outText = result.text;
  return true;
}

bool sherpaonnx_punct_offline_has_instance(const std::string &instanceId) {
  return static_cast<bool>(g_punct_offline.acquire(instanceId));
}

bool sherpaonnx_punct_online_has_instance(const std::string &instanceId) {
  return static_cast<bool>(g_punct_online.acquire(instanceId));
}

// --- Offline (SherpaOnnxPunctuationHelper) ---

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  return InitializeEngine<sherpaonnx::PunctuationOfflineEngineConfig>(
      env, g_punct_offline, instanceId, options, modelPaths, quiesce, sherpaonnx::ResolvePunctuationOfflineInit);
}

// The usable-engine check of an id (under a lease): throws PUNCTUATION_INVALID_ARGUMENT for a blank
// id and PUNCTUATION_INSTANCE_NOT_FOUND for an id without a usable engine; nothing else. It is the
// first step of every use, so the answer for the instance comes before any buffer check.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, g_punct_offline, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeAddPunctuationOffline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring text) {
  OfflineLease inst = AcquireOrThrow(env, g_punct_offline, instanceId);
  if (!inst) return nullptr;
  const std::string in = sherpaonnx::JStringToUtf8(env, text);
  return RunResultMap(env, inst->addPunctuation(in));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeAddPunctuationOfflineFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring textInBufferId,
    jstring textInputNormalization) {
  OfflineLease inst = AcquireOrThrow(env, g_punct_offline, instanceId);
  if (!inst) return nullptr;
  const std::string bufferId = sherpaonnx::JStringToUtf8(env, textInBufferId);
  const std::string mode = sherpaonnx::JStringToUtf8(env, textInputNormalization);

  TxtOfflineTextView view;
  std::string errCode;
  std::string errMsg;
  if (!txt_acquire_offline_text_view(bufferId, /*allowEmpty=*/false, &view, &errCode, &errMsg)) {
    // The text buffer's own code (TEXT_BUFFER_NOT_FOUND, TEXT_BUFFER_EMPTY), as on iOS.
    sherpaonnx::JniThrowCoded(env, errCode.empty() ? "TEXT_BUFFER_NOT_FOUND" : errCode.c_str(),
                              errMsg.empty() ? "Offline text buffer not found: " + bufferId
                                             : errMsg + ": " + bufferId);
    return nullptr;
  }

  std::string plain(view.data, view.bytes);
  if (mode != "none") {
    plain = JavaToLowercaseUtf8(env, plain);
  }
  return RunResultMap(env, inst->addPunctuation(plain), view.lang ? view.lang : "");
}

// Destroy, deferred-free: the id is gone at once (a new use is PUNCTUATION_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its live pipeline, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  UnloadEngine(env, g_punct_offline, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_punct_offline.removeAll();
  LOGI("nativeShutdownAll offline removed=%zu", removed);
}

// --- Online (SherpaOnnxOnlinePunctuationHelper) ---

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  return InitializeEngine<sherpaonnx::PunctuationOnlineEngineConfig>(
      env, g_punct_online, instanceId, options, modelPaths, quiesce, sherpaonnx::ResolvePunctuationOnlineInit);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, g_punct_online, instanceId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeAddPunctuationOnline(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring text,
    jboolean closeFinalSentence) {
  OnlineLease inst = AcquireOrThrow(env, g_punct_online, instanceId);
  if (!inst) return nullptr;
  const std::string in = sherpaonnx::JStringToUtf8(env, text);
  return RunResultMap(env, inst->addPunctuation(in, closeFinalSentence == JNI_TRUE));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  UnloadEngine(env, g_punct_online, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_punct_online.removeAll();
  LOGI("nativeShutdownAll online removed=%zu", removed);
}

}  // extern "C"
