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
#include "jni/jni_engine_registry.h"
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

using sherpaonnx::kPunctuationCodes;

template <class Engine>
sherpaonnx::SoEngineLease<Engine> AcquireOrThrow(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry,
                                                 jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, registry, kPunctuationCodes, "punctuation", instanceId);
}

/** The whole init of an engine (see jni/jni_engine_registry.h); the facts of a success: model type and detected models. */
template <class Config, class Engine, class Resolve>
jobject InitializeEngine(JNIEnv* env, sherpaonnx::SoEngineRegistry<Engine>& registry, jstring instanceId,
                         jobject options, jobject modelPaths, jobject quiesce, Resolve&& resolve) {
  return sherpaonnx::JniInitializeEngine<Config, sherpaonnx::PunctuationInitializeResult>(
      env, registry, kPunctuationCodes, "punctuation", PUNCT_JNI_TAG, instanceId, options, modelPaths, quiesce,
      resolve,
      [](Engine& engine, const Config& config) { return engine.initialize(config); },
      [](const sherpaonnx::PunctuationInitializeResult& r) { return sherpaonnx::PunctuationLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config& config,
         const sherpaonnx::PunctuationInitializeResult&) {
        sherpaonnx::PutString(e, map, put, "modelType", config.modelType);
        sherpaonnx::JniPutDetectedModels(e, map, put, config.detectedModels);
      });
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
  sherpaonnx::JniUnloadEngine(env, g_punct_offline, kPunctuationCodes, "punctuation", PUNCT_JNI_TAG, instanceId, quiesce);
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
  sherpaonnx::JniUnloadEngine(env, g_punct_online, kPunctuationCodes, "punctuation", PUNCT_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_punct_online.removeAll();
  LOGI("nativeShutdownAll online removed=%zu", removed);
}

}  // extern "C"
