#include "common/DetectResultValue.h"
#include "jni/jni_native_guard.h"
#include "ort/NativeRunGuard.h"
#include "OcrInitJsValue.h"
#include "jni/jni_utf8.h"
#include "OcrDetect.h"
#include "OcrEngine.h"
#include "OcrRunTracker.h"
#include "sherpa-onnx-ocr-init.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_coded.h"
#include "jni/jni_engine_registry.h"
#include "OcrRecognizeJsValue.h"
#include "OcrTextPopulate.h"
#include "jni/jni_result.h"
#include "OcrTypes.h"
#include "SoCancel.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"

#include <android/log.h>
#include <jni.h>

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define TAG "SherpaOnnx:ocr"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

namespace {

sherpa_onnx::ocr::OcrGranularity ParseGranularity(const std::string& raw) {
  if (raw == "word") return sherpa_onnx::ocr::OcrGranularity::kWord;
  if (raw == "block") return sherpa_onnx::ocr::OcrGranularity::kBlock;
  return sherpa_onnx::ocr::OcrGranularity::kLine;
}

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine.
sherpaonnx::SoEngineRegistry<sherpa_onnx::ocr::OcrEngine> g_ocr;
using OcrLease = sherpaonnx::SoEngineLease<sherpa_onnx::ocr::OcrEngine>;

using sherpaonnx::kOcrCodes;

/**
 * One recognize between its start on the module thread and its end on the worker: the run
 * registration (so a destroy or re-init stops it), the engine lease and the cancel registration.
 * All three are taken on the module thread, before the run is queued (nativeBeginRecognize), so a
 * cancel that follows finds the operation and a destroy resolves without waiting for the run.
 */
struct OcrRecognizeHandle {
  std::string instanceId;
  sherpa_onnx::ocr::OcrRunPtr run;
  OcrLease lease;
  std::unique_ptr<sherpaonnx::cancel::ScopedCancel> cancel;
  ~OcrRecognizeHandle() { sherpa_onnx::ocr::OcrRuns().End(instanceId, run); }
};

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// stops its recognize runs. Returns success with the model facts (family, tasks, granularities,
// capabilities), or `code` (the OCR code row) and `error`, with the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeInitialize(JNIEnv* env, jclass /*clazz*/, jstring instanceId,
                                                   jobject options, jobject modelPaths, jobject quiesce) {
  using Config = sherpa_onnx::ocr::OcrEngineConfig;
  using Result = sherpa_onnx::ocr::OcrInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_ocr, kOcrCodes, "OCR", "SherpaOnnx:ocr", instanceId, options, modelPaths, quiesce,
      sherpaonnx::ResolveOcrInit,
      [](sherpa_onnx::ocr::OcrEngine& engine, const Config& config) { return engine.Initialize(config); },
      [](const Result& r) { return sherpaonnx::OcrLoadError(r); },
      [](const Config& config, const Result& result, const std::string& id) {
        return sherpa_onnx::ocr::BuildOcrInitJsValue(
            id, sherpa_onnx::ocr::CapabilitiesForFamily(config.modelType), result);
      });
}

// Stops the recognize runs of the instance (the quiesce step of a re-init or a destroy runs it
// through the `quiesce` Runnable); the runs end with OCR_CANCELLED.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeStopRuns(JNIEnv* env, jclass /*clazz*/, jstring instanceId) {
  sherpa_onnx::ocr::OcrRuns().StopAll(sherpaonnx::JStringToUtf8(env, instanceId));
}

// Destroy, deferred-free: the id is gone at once (a new use is OCR_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops its recognize runs, and the engine is released when its last running use
// ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeUnload(JNIEnv* env, jclass /*clazz*/, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_ocr, kOcrCodes, "OCR", "SherpaOnnx:ocr", instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeShutdownAll(JNIEnv* /*env*/, jclass /*clazz*/) {
  sherpaonnx::JniStopRunsForShutdown(TAG, [] { sherpa_onnx::ocr::OcrRuns().StopEverything(); });
  sherpaonnx::JniShutdownAll(TAG, g_ocr);
}

// Starts a recognize on the module thread: the run registration, the engine lease and the cancel
// registration (a cancel that came before belongs to an older operation of the id and is dropped:
// Early::kIgnore, like iOS). Throws coded OCR_INVALID_ARGUMENT / OCR_INSTANCE_NOT_FOUND when the
// id has no usable engine. Returns the handle nativeRecognize consumes (nativeEndRecognize frees
// it when the run never starts).
JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeBeginRecognize(JNIEnv* env, jclass /*clazz*/, jstring instanceId,
                                                       jstring operationId) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  auto handle = std::make_unique<OcrRecognizeHandle>();
  handle->instanceId = id;
  // Registered before the lease: a quiesce that closes the engine has then seen this run.
  handle->run = sherpa_onnx::ocr::OcrRuns().Begin(id);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  handle->lease = g_ocr.acquire(id, &status);
  if (!handle->lease) {
    sherpaonnx::JniThrowIfInitFailed(env, kOcrCodes, sherpaonnx::SoRegistryError(status, "OCR", id));
    return 0;
  }
  handle->cancel = std::make_unique<sherpaonnx::cancel::ScopedCancel>(
      sherpaonnx::JStringToUtf8(env, operationId), sherpaonnx::cancel::Early::kIgnore);
  return reinterpret_cast<jlong>(handle.release());
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeEndRecognize(JNIEnv* /*env*/, jclass /*clazz*/, jlong handle) {
  delete reinterpret_cast<OcrRecognizeHandle*>(handle);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeDetect(JNIEnv* env, jclass /*clazz*/,
                                               jstring modelDir,
                                               jstring modelType,
                                               jstring quantization) try {
  const auto type = sherpaonnx::JStringToUtf8(env, modelType);
  if (env->ExceptionCheck()) return nullptr;
  const auto dir = sherpaonnx::JStringToUtf8(env, modelDir);
  if (env->ExceptionCheck()) return nullptr;
  const auto quant = sherpaonnx::JStringToUtf8(env, quantization);
  if (env->ExceptionCheck()) return nullptr;
  return sherpaonnx::JniResult(env, [&] {
    return sherpaonnx::BuildDetectResultValue(
        sherpa_onnx::ocr::DetectOcrModel(dir, type.empty() ? "auto" : type, quant));
  });
} catch (...) {
  return nullptr;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_ocr_OcrNative_nativeRecognize(
    JNIEnv* env, jclass /*clazz*/, jlong handleBits, jstring imageBufferId,
    jintArray frameIndices, jstring granularity, jstring operationId,
    jint progressMinIntervalMs, jstring recognizeSpec, jstring readingDirection,
    jstring textOutBufferId) {
  // Consumes the handle (nativeBeginRecognize): the run registration, the lease and the cancel
  // registration end with this call.
  std::unique_ptr<OcrRecognizeHandle> handle(reinterpret_cast<OcrRecognizeHandle*>(handleBits));
  const std::string imageId = sherpaonnx::JStringToUtf8(env, imageBufferId);
  const std::string opId = sherpaonnx::JStringToUtf8(env, operationId);
  const std::string gran = sherpaonnx::JStringToUtf8(env, granularity);

  sherpa_onnx::ocr::OcrEngine* engine = handle ? handle->lease.get() : nullptr;
  if (!engine) {
    sherpaonnx::JniThrowCodedAscii(
        env, kOcrCodes.instanceNotFound, "OCR recognize without a leased engine");
    return nullptr;
  }

  sherpa_onnx::ocr::OcrEngine::RecognizeOptions opts;
  opts.granularity = ParseGranularity(gran);
  opts.progress_min_interval_ms =
      progressMinIntervalMs < 0 ? 0 : static_cast<int>(progressMinIntervalMs);
  opts.recognize_spec = sherpaonnx::JStringToUtf8(env, recognizeSpec);
  if (sherpaonnx::JStringToUtf8(env, readingDirection) == "rtl") {
    opts.reading_direction = sherpa_onnx::ocr::OcrReadingDirection::kRtl;
  }
  const std::string textId = sherpaonnx::JStringToUtf8(env, textOutBufferId);
  if (frameIndices != nullptr) {
    const jsize n = env->GetArrayLength(frameIndices);
    jint* elems = env->GetIntArrayElements(frameIndices, nullptr);
    if (elems) {
      opts.frame_indices.assign(elems, elems + n);
      env->ReleaseIntArrayElements(frameIndices, elems, JNI_ABORT);
    }
  }

  // The cancel flag was registered on the module thread (nativeBeginRecognize); a stop of the
  // run (destroy or re-init of the instance) ends the recognize the same way.
  {
    const auto token = handle->cancel->token();
    const auto run = handle->run;
    opts.cancel = [token, run]() { return token->IsCancelled() || run->IsStopped(); };
  }

  JavaVM* jvm = nullptr;
  env->GetJavaVM(&jvm);
  jclass progressClass = env->FindClass("com/sherpaonnx/ocr/OcrNative");
  jmethodID progressMethod =
      progressClass
          ? env->GetStaticMethodID(progressClass, "onNativeProgress",
                                   "(Ljava/lang/String;IILjava/lang/String;II)V")
          : nullptr;
  jobject globalClass =
      progressClass ? env->NewGlobalRef(progressClass) : nullptr;
  if (progressClass) env->DeleteLocalRef(progressClass);

  if (jvm && globalClass && progressMethod && !opId.empty()) {
    opts.progress = [jvm, globalClass, progressMethod, opId](
                        const sherpa_onnx::ocr::OcrProgressTick& tick) {
      JNIEnv* cbEnv = nullptr;
      bool attached = false;
      if (jvm->GetEnv(reinterpret_cast<void**>(&cbEnv), JNI_VERSION_1_6) !=
          JNI_OK) {
        if (jvm->AttachCurrentThread(&cbEnv, nullptr) != 0) return;
        attached = true;
      }
      jstring jop = sherpaonnx::NewJStringUtf8(cbEnv, opId);
      jstring jphase = sherpaonnx::NewJStringUtf8(cbEnv, tick.phase);
      cbEnv->CallStaticVoidMethod(static_cast<jclass>(globalClass), progressMethod, jop,
                                  tick.done, tick.total, jphase, tick.frame_index,
                                  tick.frame_count);
      cbEnv->DeleteLocalRef(jop);
      cbEnv->DeleteLocalRef(jphase);
      if (attached) jvm->DetachCurrentThread();
    };
  }

  auto outcome = engine->RecognizeMulti(imageId, opts);
  if (globalClass) env->DeleteGlobalRef(globalClass);

  // Shared with iOS: text, spans with frame metadata, OCR layout.
  if (outcome.ok && !textId.empty()) {
    std::string code;
    std::string message;
    if (!sherpa_onnx::ocr::PopulateTextFromOcr(textId, imageId, outcome.family, outcome.result,
                                               &code, &message)) {
      outcome.ok = false;
      outcome.errorCode = code;
      outcome.errorMessage = message;
    }
  }

  return sherpaonnx::JniResult(env, [&] {
    using so::Value;
    auto out = Value::MakeMap();
    out.Set("ok", Value::Bool(outcome.ok));
    out.Set("cancelled", Value::Bool(outcome.cancelled));
    out.Set("errorCode", Value::String(outcome.errorCode));
    out.Set("errorMessage", Value::String(outcome.errorMessage));
    if (outcome.ok) {
      out.Set("result", sherpa_onnx::ocr::BuildOcrRecognizeSuccessValue(
                            outcome.family, std::move(outcome.result)));
    }
    return out;
  });
}

}  // extern "C"
