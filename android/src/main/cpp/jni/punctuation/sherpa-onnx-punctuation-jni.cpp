#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-punctuation-init.h"
#include "PunctuationJsValue.h"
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

#include "jni/jni_result.h"
#include "punct-text-input-mode.h"

#define PUNCT_JNI_TAG "SherpaOnnx:punctuation"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, PUNCT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, PUNCT_JNI_TAG, __VA_ARGS__)

namespace {

// This runs once per offline input, on a Java entry thread. Local references
// belong to that JNI frame. Preserve the original Java exception on failure.
bool LowercaseBuffer(JNIEnv* env, const std::string& text, std::string* out) {
  jclass cls = env->FindClass("com/sherpaonnx/punctuation/core/PunctuationTextInputNormalization");
  if (!cls || env->ExceptionCheck()) return false;
  jmethodID lower = env->GetStaticMethodID(cls, "lowercase", "(Ljava/lang/String;)Ljava/lang/String;");
  if (!lower || env->ExceptionCheck()) return false;
  jstring input = sherpaonnx::NewJStringUtf8(env, text);
  if (!input || env->ExceptionCheck()) return false;
  auto result = static_cast<jstring>(env->CallStaticObjectMethod(cls, lower, input));
  if (env->ExceptionCheck() || !result) return false;
  *out = sherpaonnx::JStringToUtf8(env, result);
  return !env->ExceptionCheck();
}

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
      [](const Config& config, const sherpaonnx::PunctuationInitializeResult& load) {
        return sherpaonnx::BuildPunctuationInitJsValue(load, config.modelType, config.detectedModels);
      });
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
  return sherpaonnx::JniResult(env, "Offline punctuation", [&] {
    const std::string in = sherpaonnx::JStringToUtf8(env, text);
    if (env->ExceptionCheck()) return so::Value{};
    return sherpaonnx::BuildPunctuationRunValue(inst->addPunctuation(in));
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxPunctuationHelper_nativeAddPunctuationOfflineFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring textInBufferId,
    jstring textInputNormalization) {
  OfflineLease inst = AcquireOrThrow(env, g_punct_offline, instanceId);
  if (!inst) return nullptr;
  return sherpaonnx::JniResult(env, "Offline punctuation", [&] {
    const std::string bufferId = sherpaonnx::JStringToUtf8(env, textInBufferId);
    if (env->ExceptionCheck()) return so::Value{};
    const std::string mode = sherpaonnx::JStringToUtf8(env, textInputNormalization);
    if (env->ExceptionCheck()) return so::Value{};

    TxtOfflineTextView view;
    std::string errCode;
    std::string errMsg;
    if (!txt_acquire_offline_text_view(bufferId, /*allowEmpty=*/false, &view, &errCode, &errMsg)) {
      sherpaonnx::JniThrowCoded(env, errCode.empty() ? "TEXT_BUFFER_NOT_FOUND" : errCode.c_str(),
                                errMsg.empty() ? "Offline text buffer not found: " + bufferId
                                               : errMsg + ": " + bufferId);
      return so::Value{};
    }
    const auto& text = view.entry->text;
    std::string normalized;
    const bool lower = mode == sherpaonnx::punct_text::kInputModeLower;
    if (lower && !LowercaseBuffer(env, text, &normalized)) return so::Value{};
    auto result = inst->addPunctuation(lower ? normalized : text);
    return sherpaonnx::BuildPunctuationRunValue(std::move(result), &view.entry->lang);
  });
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
  sherpaonnx::JniShutdownAll(PUNCT_JNI_TAG ":offline", g_punct_offline);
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
  return sherpaonnx::JniResult(env, "Streaming punctuation", [&] {
    const std::string in = sherpaonnx::JStringToUtf8(env, text);
    if (env->ExceptionCheck()) return so::Value{};
    return sherpaonnx::BuildPunctuationRunValue(inst->addPunctuation(in, closeFinalSentence == JNI_TRUE));
  });
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_punct_online, kPunctuationCodes, "punctuation", PUNCT_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_punctuation_facade_SherpaOnnxOnlinePunctuationHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniShutdownAll(PUNCT_JNI_TAG ":online", g_punct_online);
}

}  // extern "C"
