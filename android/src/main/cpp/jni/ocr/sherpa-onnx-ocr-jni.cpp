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
#include "OcrTextPopulate.h"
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

void PutInt(JNIEnv* env, jobject map, jmethodID put, const char* key, jint value) {
  jclass intClass = env->FindClass("java/lang/Integer");
  jmethodID valueOf =
      env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, value);
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, put, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  env->DeleteLocalRef(intClass);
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

void PutDouble(JNIEnv* env, jobject map, jmethodID put, const char* key,
               jdouble value) {
  jclass dblClass = env->FindClass("java/lang/Double");
  jmethodID valueOf =
      env->GetStaticMethodID(dblClass, "valueOf", "(D)Ljava/lang/Double;");
  jobject boxed = env->CallStaticObjectMethod(dblClass, valueOf, value);
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, put, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  env->DeleteLocalRef(dblClass);
}

jobject NewQuadList(JNIEnv* env, const sherpa_onnx::ocr::OcrQuad& quad) {
  jclass floatClass = env->FindClass("java/lang/Float");
  jmethodID floatValueOf =
      env->GetStaticMethodID(floatClass, "valueOf", "(F)Ljava/lang/Float;");
  jclass listClass = env->FindClass("java/util/ArrayList");
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "(I)V");
  jmethodID listAdd =
      env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject quadList = env->NewObject(listClass, listInit, 8);
  for (int i = 0; i < 8; ++i) {
    jobject f = env->CallStaticObjectMethod(floatClass, floatValueOf, quad.xy[i]);
    env->CallBooleanMethod(quadList, listAdd, f);
    env->DeleteLocalRef(f);
  }
  env->DeleteLocalRef(floatClass);
  env->DeleteLocalRef(listClass);
  return quadList;
}

const char* SpanLevelName(sherpa_onnx::ocr::OcrSpanLevel level) {
  switch (level) {
    case sherpa_onnx::ocr::OcrSpanLevel::kWord:
      return "word";
    case sherpa_onnx::ocr::OcrSpanLevel::kBlock:
      return "block";
    case sherpa_onnx::ocr::OcrSpanLevel::kLine:
    default:
      return "line";
  }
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

  PutBool(env, map, put, "ok", outcome.ok ? JNI_TRUE : JNI_FALSE);
  PutBool(env, map, put, "cancelled", outcome.cancelled ? JNI_TRUE : JNI_FALSE);
  PutString(env, map, put, "errorCode", outcome.errorCode);
  PutString(env, map, put, "errorMessage", outcome.errorMessage);
  PutInt(env, map, put, "spanCount", static_cast<int>(outcome.result.spans.size()));
  PutString(env, map, put, "family", outcome.family);
  PutString(env, map, put, "text", outcome.result.text_utf8);
  PutString(env, map, put, "raw", outcome.result.raw_utf8);
  PutString(env, map, put, "instructionSpec", outcome.result.instruction_spec);
  if (sherpa_onnx::ocr::IsOcrVlmFamily(outcome.family)) {
    PutString(env, map, put, "stopReason", outcome.result.stop_reason);
    PutBool(env, map, put, "complete", outcome.result.complete ? JNI_TRUE : JNI_FALSE);
  }
  if (outcome.result.has_content) {
    jmethodID contentPut = nullptr;
    jobject contentMap = NewHashMap(env, &contentPut);
    if (contentMap) {
      PutString(env, contentMap, contentPut, "format",
                sherpa_onnx::ocr::OcrContentFormatName(outcome.result.content.format));
      PutString(env, contentMap, contentPut, "value", outcome.result.content.value);
      if (!outcome.result.content.language.empty()) {
        PutString(env, contentMap, contentPut, "language",
                  outcome.result.content.language);
      }
      jstring contentKey = env->NewStringUTF("content");
      env->CallObjectMethod(map, put, contentKey, contentMap);
      env->DeleteLocalRef(contentKey);
      env->DeleteLocalRef(contentMap);
    }
  }

  jclass arrayListClass = env->FindClass("java/util/ArrayList");
  jmethodID arrayListInit = env->GetMethodID(arrayListClass, "<init>", "()V");
  jmethodID arrayListAdd =
      env->GetMethodID(arrayListClass, "add", "(Ljava/lang/Object;)Z");
  jobject spansList = env->NewObject(arrayListClass, arrayListInit);

  for (const auto& span : outcome.result.spans) {
    jmethodID spanPut = nullptr;
    jobject spanMap = NewHashMap(env, &spanPut);
    if (!spanMap) continue;
    PutInt(env, spanMap, spanPut, "utf16Start", span.utf16_start);
    PutInt(env, spanMap, spanPut, "utf16End", span.utf16_end);
    PutString(env, spanMap, spanPut, "level", SpanLevelName(span.level));
    PutInt(env, spanMap, spanPut, "frameIndex", span.frame_index);
    PutDouble(env, spanMap, spanPut, "confidence",
              static_cast<double>(span.confidence));

    jobject quadList = NewQuadList(env, span.quad);
    jstring qkey = env->NewStringUTF("quad");
    env->CallObjectMethod(spanMap, spanPut, qkey, quadList);
    env->DeleteLocalRef(qkey);
    env->DeleteLocalRef(quadList);

    env->CallBooleanMethod(spansList, arrayListAdd, spanMap);
    env->DeleteLocalRef(spanMap);
  }

  jstring spansKey = env->NewStringUTF("spans");
  env->CallObjectMethod(map, put, spansKey, spansList);
  env->DeleteLocalRef(spansKey);
  env->DeleteLocalRef(spansList);

  jobject elementsList = env->NewObject(arrayListClass, arrayListInit);
  for (const auto& element : outcome.result.elements) {
    jmethodID elementPut = nullptr;
    jobject elementMap = NewHashMap(env, &elementPut);
    if (!elementMap) continue;
    PutString(env, elementMap, elementPut, "kind",
              sherpa_onnx::ocr::OcrElementKindName(element.kind));
    PutInt(env, elementMap, elementPut, "frameIndex", element.frame_index);
    if (element.has_quad) {
      jobject quadList = NewQuadList(env, element.quad);
      jstring qkey = env->NewStringUTF("quad");
      env->CallObjectMethod(elementMap, elementPut, qkey, quadList);
      env->DeleteLocalRef(qkey);
      env->DeleteLocalRef(quadList);
    }
    if (element.has_utf16) {
      PutInt(env, elementMap, elementPut, "utf16Start", element.utf16_start);
      PutInt(env, elementMap, elementPut, "utf16End", element.utf16_end);
    }
    if (element.heading_level) {
      PutInt(env, elementMap, elementPut, "headingLevel", *element.heading_level);
    }
    if (element.checked) {
      PutBool(env, elementMap, elementPut, "checked",
              *element.checked ? JNI_TRUE : JNI_FALSE);
    }
    env->CallBooleanMethod(elementsList, arrayListAdd, elementMap);
    env->DeleteLocalRef(elementMap);
  }
  jstring elementsKey = env->NewStringUTF("elements");
  env->CallObjectMethod(map, put, elementsKey, elementsList);
  env->DeleteLocalRef(elementsKey);
  env->DeleteLocalRef(elementsList);
  env->DeleteLocalRef(arrayListClass);

  return map;
}

}  // extern "C"
