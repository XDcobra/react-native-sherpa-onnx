#include "jni/jni_native_guard.h"
#include "ort/NativeRunGuard.h"
#include "OcrCapabilities.h"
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
#include "jni/jni_so_value.h"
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
#include "jni/jni_common.h"

using sherpaonnx::NewHashMap;

#define TAG "SherpaOnnx:ocr"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

namespace {

void PutString(JNIEnv* env, jobject map, jmethodID put, const char* key,
               const std::string& value) {
  jstring jkey = env->NewStringUTF(key);
  jstring jval = sherpaonnx::NewJStringUtf8(env, value);
  env->CallObjectMethod(map, put, jkey, jval);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(jval);
}

void PutBool(JNIEnv* env, jobject map, jmethodID put, const char* key,
             jboolean value) {
  jclass boolClass = env->FindClass("java/lang/Boolean");
  jmethodID valueOf =
      env->GetStaticMethodID(boolClass, "valueOf", "(Z)Ljava/lang/Boolean;");
  jobject boxed = env->CallStaticObjectMethod(boolClass, valueOf, value);
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, put, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  env->DeleteLocalRef(boolClass);
}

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

void PutStringList(JNIEnv* env, jobject map, jmethodID put, const char* key, const std::vector<std::string>& items) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject list = env->NewObject(listClass, listInit);
  for (const auto& item : items) {
    jstring jitem = sherpaonnx::NewJStringUtf8(env, item);
    env->CallBooleanMethod(list, listAdd, jitem);
    env->DeleteLocalRef(jitem);
  }
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, put, jkey, list);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(list);
  env->DeleteLocalRef(listClass);
}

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
      [](JNIEnv* e, jobject map, jmethodID put, const Config& config, const Result&) {
        sherpaonnx::PutString(e, map, put, "modelType", config.modelType);
        sherpaonnx::JniPutDetectedModels(e, map, put, config.detectedModels);
        const auto caps = sherpa_onnx::ocr::CapabilitiesForFamily(config.modelType);
        PutStringList(e, map, put, "tasks", caps.tasks);
        std::vector<std::string> granularities;
        for (const auto g : caps.granularities) granularities.emplace_back(sherpa_onnx::ocr::GranularityName(g));
        PutStringList(e, map, put, "granularities", granularities);
        PutBool(e, map, put, "supportsCrop", caps.supports_crop ? JNI_TRUE : JNI_FALSE);
        PutBool(e, map, put, "producesElements", caps.produces_elements ? JNI_TRUE : JNI_FALSE);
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
  sherpa_onnx::ocr::OcrRuns().StopEverything();
  const size_t removed = g_ocr.removeAll();
  LOGI("nativeShutdownAll removed=%zu", removed);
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
                                               jstring quantization) {
  const std::string type = sherpaonnx::JStringToUtf8(env, modelType);
  auto detect = sherpa_onnx::ocr::DetectOcrModel(
      sherpaonnx::JStringToUtf8(env, modelDir), type.empty() ? "auto" : type,
      sherpaonnx::JStringToUtf8(env, quantization));
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!map) return nullptr;
  PutBool(env, map, put, "success", detect.ok ? JNI_TRUE : JNI_FALSE);
  PutString(env, map, put, "modelType", detect.modelType);
  PutString(env, map, put, "family", detect.family);
  PutBool(env, map, put, "hasDet", detect.hasDet ? JNI_TRUE : JNI_FALSE);
  PutBool(env, map, put, "hasRec", detect.hasRec ? JNI_TRUE : JNI_FALSE);
  PutBool(env, map, put, "hasCls", detect.hasCls ? JNI_TRUE : JNI_FALSE);
  PutBool(env, map, put, "hasRecYml", detect.hasRecYml ? JNI_TRUE : JNI_FALSE);
  if (!detect.quantization.empty()) {
    PutString(env, map, put, "quantization", detect.quantization);
  }
  if (!detect.sizeTier.empty()) {
    PutString(env, map, put, "sizeTier", detect.sizeTier);
  }
  if (!detect.errorMessage.empty()) {
    PutString(env, map, put, "error", detect.errorMessage);
  }

  sherpaonnx::PutPathsMap(env, map, put,
                          sherpaonnx::OcrModelPathsToStringMap(detect.paths));

  jclass arrayListClass = env->FindClass("java/util/ArrayList");
  jmethodID arrayListCtor =
      arrayListClass ? env->GetMethodID(arrayListClass, "<init>", "()V")
                     : nullptr;
  jmethodID arrayListAdd =
      arrayListClass
          ? env->GetMethodID(arrayListClass, "add", "(Ljava/lang/Object;)Z")
          : nullptr;

  if (!detect.detectionSources.empty() && arrayListClass && arrayListCtor &&
      arrayListAdd) {
    jobject sources = env->NewObject(arrayListClass, arrayListCtor);
    if (sources) {
      for (const auto& src : detect.detectionSources) {
        jstring s = sherpaonnx::NewJStringUtf8(env, src);
        if (s) {
          env->CallBooleanMethod(sources, arrayListAdd, s);
          env->DeleteLocalRef(s);
        }
      }
      jstring key = env->NewStringUTF("detectionSources");
      if (key) {
        env->CallObjectMethod(map, put, key, sources);
        env->DeleteLocalRef(key);
      }
    }
  }

  if (arrayListClass && arrayListCtor && arrayListAdd) {
    jobject models = env->NewObject(arrayListClass, arrayListCtor);
    if (models) {
      for (const auto& m : detect.detectedModels) {
        jmethodID entryPut = nullptr;
        jobject entry = NewHashMap(env, &entryPut);
        if (!entry) continue;
        PutString(env, entry, entryPut, "type", m.type);
        PutString(env, entry, entryPut, "modelDir", m.modelDir);
        env->CallBooleanMethod(models, arrayListAdd, entry);
      }
      jstring key = env->NewStringUTF("detectedModels");
      if (key) {
        env->CallObjectMethod(map, put, key, models);
        env->DeleteLocalRef(key);
      }
    }
  }
  if (arrayListClass) env->DeleteLocalRef(arrayListClass);

  if (!detect.languages.empty()) {
    std::vector<sherpaonnx::PublicLanguageRow> rows;
    rows.reserve(detect.languages.size());
    for (const auto& lang : detect.languages) {
      rows.push_back(
          sherpaonnx::PublicLanguageRow{lang.iso6391Hint, lang.id});
    }
    jobject derivedLangs =
        sherpaonnx::BuildPublicLanguageRowList(env, rows);
    if (derivedLangs) {
      jstring keyLang = env->NewStringUTF("languages");
      if (keyLang) {
        env->CallObjectMethod(map, put, keyLang, derivedLangs);
        env->DeleteLocalRef(keyLang);
      }
      env->DeleteLocalRef(derivedLangs);
    }
  }

  PutString(env, map, put, "errorCode", detect.errorCode);
  PutString(env, map, put, "errorMessage", detect.errorMessage);
  return map;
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

  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!map) return nullptr;
  sherpa_onnx::ocr::OcrEngine* engine = handle ? handle->lease.get() : nullptr;
  if (!engine) {
    PutBool(env, map, put, "ok", JNI_FALSE);
    PutString(env, map, put, "errorCode", kOcrCodes.instanceNotFound);
    PutString(env, map, put, "errorMessage", "OCR recognize without a leased engine");
    return map;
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

  // The success payload is the one shared so::Value (ocr/OcrRecognizeJsValue.h: no spans, they
  // stay in the text buffer), converted generically and resolved by Kotlin through JniWritables.
  // It is built and converted first: a payload the VM cannot build is one coded error, never a
  // partial result.
  jobject jpayload = nullptr;
  if (outcome.ok) {
    so::Value payload = sherpa_onnx::ocr::BuildOcrRecognizeSuccessValue(
        outcome.family, std::move(outcome.result));
    bool converted = false;
    jpayload = sherpaonnx::SoValueToJObject(env, payload, &converted);
    if (!converted) {
      outcome.ok = false;
      outcome.errorCode = "OCR_INTERNAL_ERROR";
      outcome.errorMessage = "recognize result could not be converted for the bridge";
    }
  }

  // The control fields stay here (Kotlin rejects on them).
  PutBool(env, map, put, "ok", outcome.ok ? JNI_TRUE : JNI_FALSE);
  PutBool(env, map, put, "cancelled", outcome.cancelled ? JNI_TRUE : JNI_FALSE);
  PutString(env, map, put, "errorCode", outcome.errorCode);
  PutString(env, map, put, "errorMessage", outcome.errorMessage);
  if (jpayload) {
    jstring resultKey = env->NewStringUTF("result");
    env->CallObjectMethod(map, put, resultKey, jpayload);
    env->DeleteLocalRef(resultKey);
    env->DeleteLocalRef(jpayload);
  }

  return map;
}

}  // extern "C"
