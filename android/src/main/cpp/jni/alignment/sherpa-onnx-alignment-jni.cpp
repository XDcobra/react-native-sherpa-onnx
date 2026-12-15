/**
 * JNI bridge for shared alignment engine (proportional / estimated / accurate).
 */

#include <jni.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "alignment-engine.h"
#include "init/SoEngineRegistry.h"
#include "jni/jni_engine_registry.h"
#include "sherpa-onnx-alignment-init.h"
#include "sherpa_onnx_alignment_engine.hpp"
#include "sherpa_onnx_ctc_alignment.hpp"
#include "sherpa-onnx-detect-jni-common.h"
#include "CodedSplit.h"
#include "jni/jni_coded.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_utf8.h"
#include "jni/offline_pcm_view.h"
#include "TextRegistry.h"
#include "ort/NativeRunGuard.h"
#include <android/log.h>
#include "jni/jni_common.h"

using sherpaonnx::JStringToUtf8;

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine. An engine without a model is registered with a null
// session (proportional, estimated and vad need none; accurate answers ALIGNMENT_MODEL_MISSING).
sherpaonnx::SoEngineRegistry<sherpaonnx::AlignmentEngine> g_alignment;
using AlignmentLease = sherpaonnx::SoEngineLease<sherpaonnx::AlignmentEngine>;

using sherpaonnx::kAlignmentCodes;

#define ALIGNMENT_JNI_TAG "SherpaOnnx:alignment"

AlignmentLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, g_alignment, kAlignmentCodes, "alignment", instanceId);
}

bool PutDouble(JNIEnv* env, jobject map, jmethodID putId, const char* key, double value) {
  // Thread-safe one-time initialization of the cached Double class ref and valueOf ID.
  static std::once_flag initFlag;
  static jclass doubleClassGlobal = nullptr;
  static jmethodID valueOfId = nullptr;
  static bool initOk = false;

  std::call_once(initFlag, [&env]() {
    jclass local = env->FindClass("java/lang/Double");
    if (!local) {
      return;
    }
    doubleClassGlobal = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    if (!doubleClassGlobal) {
      return;
    }
    valueOfId = env->GetStaticMethodID(doubleClassGlobal, "valueOf", "(D)Ljava/lang/Double;");
    if (!valueOfId) {
      env->DeleteGlobalRef(doubleClassGlobal);
      doubleClassGlobal = nullptr;
      return;
    }
    initOk = true;
  });

  if (!initOk || !doubleClassGlobal || !valueOfId) {
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(doubleClassGlobal, valueOfId, static_cast<jdouble>(value));
  if (!boxed) {
    return false;
  }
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

std::vector<int32_t> JIntArrayToVector(JNIEnv* env, jintArray array) {
  if (array == nullptr) {
    return {};
  }
  const jsize n = env->GetArrayLength(array);
  if (n <= 0) {
    return {};
  }
  std::vector<jint> tmp(static_cast<size_t>(n));
  env->GetIntArrayRegion(array, 0, n, tmp.data());
  std::vector<int32_t> out;
  out.reserve(static_cast<size_t>(n));
  for (jint v : tmp) {
    out.push_back(static_cast<int32_t>(v));
  }
  return out;
}

jobject BuildSubtitleList(
    JNIEnv* env,
    const std::vector<sherpa_onnx::alignment::SubtitleItem>& items) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) {
    return nullptr;
  }
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  if (!listInit || !listAdd) {
    env->DeleteLocalRef(listClass);
    return nullptr;
  }
  jobject list = env->NewObject(listClass, listInit);
  env->DeleteLocalRef(listClass);
  if (!list) {
    return nullptr;
  }

  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) {
    env->DeleteLocalRef(list);
    return nullptr;
  }
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(mapClass, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    env->DeleteLocalRef(list);
    return nullptr;
  }

  for (const auto& it : items) {
    jobject row = env->NewObject(mapClass, mapInit);
    if (!row) {
      continue;
    }
    sherpaonnx::PutString(env, row, mapPut, "text", it.text);
    PutDouble(env, row, mapPut, "start", it.start_s);
    PutDouble(env, row, mapPut, "end", it.end_s);
    env->CallBooleanMethod(list, listAdd, row);
    env->DeleteLocalRef(row);
  }
  env->DeleteLocalRef(mapClass);
  return list;
}

jobject AlignmentResultToJavaHashMap(
    JNIEnv* env,
    const sherpa_onnx::alignment::AlignmentResult& result) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) {
    return nullptr;
  }
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(mapClass, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jobject map = env->NewObject(mapClass, mapInit);
  env->DeleteLocalRef(mapClass);
  if (!map) {
    return nullptr;
  }

  jobject subtitles = BuildSubtitleList(env, result.subtitles);
  if (subtitles) {
    jstring key = env->NewStringUTF("subtitles");
    if (key) {
      env->CallObjectMethod(map, mapPut, key, subtitles);
      env->DeleteLocalRef(key);
    }
    env->DeleteLocalRef(subtitles);
  }

  sherpaonnx::PutString(env, map, mapPut, "timingMode", result.timing_mode);
  return map;
}

jobject ForcedCtcResultToJavaHashMap(
    JNIEnv* env,
    const sherpa_onnx::alignment::ForcedCtcResult& result) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) {
    return nullptr;
  }
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(mapClass, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  jobject map = env->NewObject(mapClass, mapInit);
  if (!map) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  jclass listClass = env->FindClass("java/util/ArrayList");
  jmethodID listInit = listClass ? env->GetMethodID(listClass, "<init>", "()V") : nullptr;
  jmethodID listAdd = listClass ? env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z") : nullptr;
  jobject tokens = (listClass && listInit) ? env->NewObject(listClass, listInit) : nullptr;

  if (tokens && mapClass && mapPut) {
    for (const auto& token : result.tokens) {
      jobject row = env->NewObject(mapClass, mapInit);
      if (!row) {
        continue;
      }
      sherpaonnx::PutString(env, row, mapPut, "text", token.text);
      PutDouble(env, row, mapPut, "startMs", token.start_ms);
      PutDouble(env, row, mapPut, "endMs", token.end_ms);
      if (listAdd) {
        env->CallBooleanMethod(tokens, listAdd, row);
      }
      env->DeleteLocalRef(row);
    }
  }

  if (tokens) {
    jstring tokensKey = env->NewStringUTF("tokens");
    if (tokensKey) {
      env->CallObjectMethod(map, mapPut, tokensKey, tokens);
      env->DeleteLocalRef(tokensKey);
    }
    env->DeleteLocalRef(tokens);
  }

  jclass integerClass = env->FindClass("java/lang/Integer");
  jmethodID integerValueOf =
      integerClass ? env->GetStaticMethodID(integerClass, "valueOf", "(I)Ljava/lang/Integer;") : nullptr;
  if (integerClass && integerValueOf) {
    jobject boxed = env->CallStaticObjectMethod(
        integerClass,
        integerValueOf,
        static_cast<jint>(result.consumed_token_count));
    if (boxed) {
      jstring key = env->NewStringUTF("consumedTokenCount");
      if (key) {
        env->CallObjectMethod(map, mapPut, key, boxed);
        env->DeleteLocalRef(key);
      }
      env->DeleteLocalRef(boxed);
    }
  }
  if (integerClass) {
    env->DeleteLocalRef(integerClass);
  }

  jobject diagnostics = env->NewObject(mapClass, mapInit);
  if (diagnostics) {
    PutDouble(env, diagnostics, mapPut, "ctcBlankRatio", result.diagnostics.ctc_blank_ratio);
    PutDouble(
        env,
        diagnostics,
        mapPut,
        "framesProcessed",
        static_cast<double>(result.diagnostics.frames_processed));
    jstring key = env->NewStringUTF("diagnostics");
    if (key) {
      env->CallObjectMethod(map, mapPut, key, diagnostics);
      env->DeleteLocalRef(key);
    }
    env->DeleteLocalRef(diagnostics);
  }

  if (listClass) {
    env->DeleteLocalRef(listClass);
  }
  env->DeleteLocalRef(mapClass);
  return map;
}

// The one crossing of a failed alignment run: NativeCodedException with code and message apart.
// The engine throws its own failures as SoCodedError (caught before this); a run that failed off
// cpu keeps ALIGNMENT_PROVIDER_FAILED (the shared provider look); any other text gets
// `fallbackCode`.
// The RunEngine provider text `ALIGNMENT_PROVIDER_FAILED: <message>` crosses as code and message
// apart (the message without the "CODE: " prefix).
void SplitProviderFailure(const std::string& raw, std::string* code, std::string* message) {
  *code = sherpaonnx::ProviderFailureCode(raw);
  *message = raw;
  std::string splitCode;
  std::string splitMessage;
  if (!code->empty() && so_coded_split(raw, {"ALIGNMENT_"}, &splitCode, &splitMessage) &&
      splitCode == *code) {
    *message = splitMessage;
  }
}

void ThrowAlignmentFailure(JNIEnv* env, const char* fallbackCode, const std::string& raw) {
  std::string provider;
  std::string message;
  SplitProviderFailure(raw, &provider, &message);
  sherpaonnx::JniThrowCoded(env, provider.empty() ? fallbackCode : provider.c_str(), message);
}

// The audio input of a run (common/OfflineRunCodes.h): the codes of every module. A slice of the
// buffer that holds no samples lies outside it (ALIGNMENT_ANCHOR_OUT_OF_RANGE, as on iOS); the
// whole buffer being empty is ALIGNMENT_BUFFER_EMPTY.
void AcquireAlignAudio(JNIEnv* env, jstring bufferId, jint startSample, jint endSampleExclusive,
                       PaOfflineSampleView* view) {
  const SoError err = so_acquire_offline_input(so_offline_run::kAlignment,
                                               sherpaonnx::JStringToUtf8(env, bufferId),
                                               static_cast<int>(startSample),
                                               static_cast<int>(endSampleExclusive), view);
  if (!err) return;
  if (startSample >= 0 && std::strcmp(err.code, so_offline_run::kAlignment.bufferEmpty) == 0) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                       "failed to resolve pcm slice from offline buffer.");
  }
  throw SoCodedError(err);
}

std::string ResolveAlignText(JNIEnv* env, jstring jText, jstring jTextBufferId) {
  const std::string textId = JStringToUtf8(env, jTextBufferId);
  if (!textId.empty()) {
    TxtOfflineTextView view;
    std::string errCode;
    std::string errMsg;
    if (!txt_acquire_offline_text_view(textId, /*allowEmpty=*/false, &view, &errCode, &errMsg)) {
      // As on iOS: a missing text buffer, else an empty one.
      if (errCode == "TEXT_BUFFER_NOT_FOUND") {
        throw SoCodedError("ALIGNMENT_BUFFER_NOT_FOUND", "Offline text buffer not found: " + textId);
      }
      throw SoCodedError("ALIGNMENT_BUFFER_EMPTY",
                         "Offline text buffer is empty or not populated: " + textId);
    }
    return std::string(view.data, view.bytes);
  }
  return JStringToUtf8(env, jText);
}

}  // namespace

extern "C" {

// One call for the whole init (jni/jni_engine_registry.h): the options are resolved first (a
// failure leaves the old engine untouched), then the registry re-inits the id and `quiesce.run()`
// is the (no-op) quiesce step: an alignment engine has no live pipeline. Returns success with the
// model facts (`hasModel`, `vocabPath`), or `code` (the alignment code row) and `error`, with the
// provider fields either way. An init without a model folder or model paths registers an engine
// without a session.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  using Config = sherpaonnx::AlignmentEngineConfig;
  using Result = sherpaonnx::AlignmentInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, g_alignment, kAlignmentCodes, "alignment", ALIGNMENT_JNI_TAG, instanceId, options, modelPaths, quiesce,
      sherpaonnx::ResolveAlignmentInit,
      [](sherpaonnx::AlignmentEngine& engine, const Config& config) { return engine.Initialize(config); },
      [](const Result& r) { return sherpaonnx::AlignmentLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config& config, const Result&) {
        sherpaonnx::PutBoolean(e, map, put, "hasModel", config.hasModel);
        sherpaonnx::PutString(e, map, put, "vocabPath", config.vocabPath);
      });
}

// Throws coded ALIGNMENT_INVALID_ARGUMENT / ALIGNMENT_INSTANCE_NOT_FOUND when the id has no usable
// engine (the instance first, before a run reads its buffers), so the check and the answer are
// one call.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireOrThrow(env, instanceId);
}

// Destroy, deferred-free: the id is gone at once (a new use is ALIGNMENT_INSTANCE_NOT_FOUND), the
// engine (its session) is released when its last running use ends (at once when none runs).
// Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_alignment, kAlignmentCodes, "alignment", ALIGNMENT_JNI_TAG, instanceId,
                              quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  const size_t removed = g_alignment.removeAll();
  __android_log_print(ANDROID_LOG_INFO, ALIGNMENT_JNI_TAG, "nativeShutdownAll removed=%zu", removed);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignProportional(
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jint jTotalSamples, jint jSampleRate,
    jstring jGranularity, jstring jTextBufferId) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole run (the
  // engine may have no model: proportional needs none).
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    auto result = sherpa_onnx::alignment::AlignProportional(
        text,
        static_cast<int32_t>(jTotalSamples),
        static_cast<int32_t>(jSampleRate),
        granularity);
    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_OUT_OF_MEMORY", "proportional alignment out of memory");
    return nullptr;
  } catch (const SoCodedError& e) {
    so_throw_coded(env, e);
    return nullptr;
  } catch (const std::exception& e) {
    ThrowAlignmentFailure(env, "ALIGNMENT_FAILED", e.what());
    return nullptr;
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_FAILED", "Proportional alignment failed");
    return nullptr;
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignEstimated(
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jintArray jSegmentSampleCounts,
    jint jSampleRate, jstring jGranularity, jstring jTextBufferId) {
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::vector<int32_t> counts = JIntArrayToVector(env, jSegmentSampleCounts);

    auto result = sherpa_onnx::alignment::AlignEstimated(
        text,
        counts,
        static_cast<int32_t>(jSampleRate),
        granularity);
    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_OUT_OF_MEMORY", "estimated alignment out of memory");
    return nullptr;
  } catch (const SoCodedError& e) {
    so_throw_coded(env, e);
    return nullptr;
  } catch (const std::exception& e) {
    ThrowAlignmentFailure(env, "ALIGNMENT_FAILED", e.what());
    return nullptr;
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_FAILED", "Estimated alignment failed");
    return nullptr;
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jstring jBufferId, jint jStartSample,
    jint jEndSampleExclusive, jint jSampleRate, jstring jGranularity, jstring jTextBufferId) {
  // One lease for the whole run: the model check, the buffer reads and the align call.
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    if (!jBufferId) {
      throw SoCodedError("ALIGNMENT_NATIVE_ACCURATE_FAILED", "null argument");
    }
    // ALIGNMENT_MODEL_MISSING when the engine was created without a model.
    auto& session = engine->RequireSession();
    const std::string granularity = JStringToUtf8(env, jGranularity);

    // The audio first, then the text (the one order of the offline runs).
    PaOfflineSampleView view;
    AcquireAlignAudio(env, jBufferId, jStartSample, jEndSampleExclusive, &view);
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateFromPcm(
        session, text, view.data, view.count, view.sampleRate, granularity);
    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the exception follows after the chain.
  } catch (const SoCodedError& e) {
    so_throw_coded(env, e);
    return nullptr;
  } catch (const std::exception& e) {
    ThrowAlignmentFailure(env, "ALIGNMENT_NATIVE_ACCURATE_FAILED", e.what());
    return nullptr;
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_NATIVE_UNKNOWN", "Accurate alignment (PCM) failed");
    return nullptr;
  }
  sherpaonnx::JniThrowCoded(env, "ALIGNMENT_OUT_OF_MEMORY", "native accurate alignment out of memory");
  return nullptr;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateForcedCtcFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jWindowText, jstring jBufferId,
    jint jStartSample, jint jEndSampleExclusive, jint jSampleRate, jstring jGranularity, jstring jLanguage) {
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    if (!jWindowText || !jBufferId) {
      throw SoCodedError("ALIGNMENT_FORCED_CTC_FAILED", "null argument");
    }
    auto& session = engine->RequireSession();
    const std::string windowText = JStringToUtf8(env, jWindowText);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string language = JStringToUtf8(env, jLanguage);

    PaOfflineSampleView view;
    AcquireAlignAudio(env, jBufferId, jStartSample, jEndSampleExclusive, &view);
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
        session, windowText, view.data, view.count, view.sampleRate, granularity, language);
    return ForcedCtcResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the exception follows after the chain.
  } catch (const SoCodedError& e) {
    so_throw_coded(env, e);
    return nullptr;
  } catch (const std::exception& e) {
    ThrowAlignmentFailure(env, "ALIGNMENT_FORCED_CTC_FAILED", e.what());
    return nullptr;
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, "ALIGNMENT_NATIVE_UNKNOWN", "forced CTC alignment failed");
    return nullptr;
  }
  sherpaonnx::JniThrowCoded(env, "ALIGNMENT_OUT_OF_MEMORY", "forced CTC alignment out of memory");
  return nullptr;
}

}  // extern "C"
