/**
 * JNI bridge for shared alignment engine (proportional / estimated / accurate).
 */

#include <jni.h>

#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "sherpa_onnx_alignment_engine.hpp"
#include "sherpa_onnx_ctc_alignment.hpp"
#include "sherpa-onnx-detect-jni-common.h"
#include "jni/jni_utf8.h"
#include "jni/offline_pcm_view.h"
#include "TextRegistry.h"

namespace {

// What one native alignment call reports about its provider, into the caller's String[3]:
// [0] the execution provider, [1] the attempt report JSON ("" when the call never reached a
// session), [2] "true" when this call created or rebuilt the alignment session (sticky: a later
// native run of the same call never turns it back to "false"). Called on success and after
// every catch has unwound, before the Java exception is thrown (a JNI call with an exception
// pending is not allowed). An out-of-memory catch only sets a flag: no Java string is allocated
// inside it. Paths and ONNX Runtime messages are not Modified UTF-8, hence NewJStringUtf8.
void StoreProviderOut(JNIEnv* env, jobjectArray out,
                      const sherpa_onnx::ctc_alignment::ProviderInfo& info) noexcept {
  // Never throws and never leaves a Java exception pending: a failed allocation (here or in
  // NewString) drops the report and keeps the error the caller is about to throw.
  try {
    if (out == nullptr || env->GetArrayLength(out) < 3) return;
    const std::string sessionCreated = info.session_created ? "true" : "false";
    const std::string* values[3] = {&info.execution_provider, &info.report, &sessionCreated};
    for (jsize i = 0; i < 3; ++i) {
      if (i == 2 && !info.session_created) {
        // Keep a "true" an earlier run of this call stored.
        jobject previous = env->GetObjectArrayElement(out, i);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          return;
        }
        if (previous != nullptr) {
          env->DeleteLocalRef(previous);
          continue;
        }
      }
      jstring text = sherpaonnx::NewJStringUtf8(env, *values[i]);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
      }
      if (text == nullptr) continue;
      env->SetObjectArrayElement(out, i, text);
      env->DeleteLocalRef(text);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
      }
    }
  } catch (...) {
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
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

std::string JStringToUtf8(JNIEnv* env, jstring value) {
  if (value == nullptr) {
    return "";
  }
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (chars == nullptr) {
    throw std::runtime_error("Failed to read UTF-8 string from JNI");
  }
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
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

std::string WithAlignmentCodePrefix(const std::string& message, const char* fallbackCode) {
  if (message.rfind("ALIGNMENT_", 0) == 0) {
    return message;
  }

  std::string out = fallbackCode;
  out += ": ";
  out += message;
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

void ThrowRuntimeException(JNIEnv* env, const char* message) {
  jclass ex = env->FindClass("java/lang/RuntimeException");
  if (ex) {
    env->ThrowNew(ex, message != nullptr ? message : "Alignment JNI error");
    env->DeleteLocalRef(ex);
  }
}

std::string ResolveAlignText(JNIEnv* env, jstring jText, jstring jTextBufferId) {
  const std::string textId = JStringToUtf8(env, jTextBufferId);
  if (!textId.empty()) {
    TxtOfflineTextView view;
    std::string errCode;
    std::string errMsg;
    if (!txt_acquire_offline_text_view(textId, /*allowEmpty=*/false, &view, &errCode, &errMsg)) {
      throw std::runtime_error(errMsg.empty() ? "Offline text buffer not found" : errMsg);
    }
    return std::string(view.data, view.bytes);
  }
  return JStringToUtf8(env, jText);
}

}  // namespace

extern "C" JNIEXPORT jobject JNICALL Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignProportional(
    JNIEnv* env,
    jobject /* this */,
    jstring jText,
    jint jTotalSamples,
    jint jSampleRate,
    jstring jGranularity,
    jstring jTextBufferId) {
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
    ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: proportional alignment out of memory");
    return nullptr;
  } catch (const std::exception& e) {
    ThrowRuntimeException(env, e.what());
    return nullptr;
  } catch (...) {
    ThrowRuntimeException(env, "Proportional alignment failed");
    return nullptr;
  }
}

extern "C" JNIEXPORT jobject JNICALL Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignEstimated(
    JNIEnv* env,
    jobject /* this */,
    jstring jText,
    jintArray jSegmentSampleCounts,
    jint jSampleRate,
    jstring jGranularity,
    jstring jTextBufferId) {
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
    ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: estimated alignment out of memory");
    return nullptr;
  } catch (const std::exception& e) {
    ThrowRuntimeException(env, e.what());
    return nullptr;
  } catch (...) {
    ThrowRuntimeException(env, "Estimated alignment failed");
    return nullptr;
  }
}

extern "C" JNIEXPORT jobject JNICALL Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateFromFloatPcm(
    JNIEnv* env,
    jobject /* this */,
    jstring jModelPath,
    jstring jText,
    jfloatArray jSamples,
    jint jSampleRate,
    jstring jGranularity,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  try {
    if (!jModelPath || !jText || !jSamples) {
      throw std::runtime_error("ALIGNMENT_NATIVE_ACCURATE_FAILED: null argument");
    }

    const std::string modelPath = JStringToUtf8(env, jModelPath);
    const std::string text = JStringToUtf8(env, jText);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string vocabPath = JStringToUtf8(env, jVocabPath);
    const std::string provider = JStringToUtf8(env, jProvider);

    if (modelPath.empty()) {
      throw std::runtime_error("ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required");
    }

    const jsize n = env->GetArrayLength(jSamples);
    if (n <= 0) {
      throw std::runtime_error("ALIGNMENT_NATIVE_ACCURATE_FAILED: samples array is empty");
    }
    std::vector<float> samples(static_cast<size_t>(n));
    env->GetFloatArrayRegion(jSamples, 0, n, samples.data());

    auto result = sherpa_onnx::alignment::AlignAccurateFromPcm(
        modelPath,
        text,
        samples.data(),
        samples.size(),
        static_cast<int32_t>(jSampleRate),
        granularity,
        vocabPath,
        provider,
        static_cast<int32_t>(jNumThreads),
        &providerInfo);

    StoreProviderOut(env, jProviderOut, providerInfo);

    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the report and the exception follow after the chain.
  } catch (const std::exception& e) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(
        env,
        WithAlignmentCodePrefix(e.what(), "ALIGNMENT_NATIVE_ACCURATE_FAILED").c_str());
    return nullptr;
  } catch (...) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, "ALIGNMENT_NATIVE_UNKNOWN: Accurate alignment (PCM) failed");
    return nullptr;
  }
  // The out-of-memory catch has unwound: the buffers it held are free, so the report can go out.
  StoreProviderOut(env, jProviderOut, providerInfo);
  ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: native accurate alignment out of memory");
  return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateFromFile(
    JNIEnv* env,
    jobject /* this */,
    jstring jModelPath,
    jstring jText,
    jstring jAudioPath,
    jstring jGranularity,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  try {
    if (!jModelPath || !jText || !jAudioPath) {
      throw std::runtime_error("nativeAlignAccurateFromFile: null argument");
    }

    const std::string modelPath = JStringToUtf8(env, jModelPath);
    const std::string text = JStringToUtf8(env, jText);
    const std::string audioPath = JStringToUtf8(env, jAudioPath);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string vocabPath = JStringToUtf8(env, jVocabPath);
    const std::string provider = JStringToUtf8(env, jProvider);

    auto result = sherpa_onnx::alignment::AlignAccurateFromFile(
        modelPath,
        text,
        audioPath,
        granularity,
        vocabPath,
        provider,
        static_cast<int32_t>(jNumThreads),
        &providerInfo);

    StoreProviderOut(env, jProviderOut, providerInfo);

    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::exception& e) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, e.what());
    return nullptr;
  } catch (...) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, "Accurate alignment (file) failed");
    return nullptr;
  }
}

extern "C" JNIEXPORT jobject JNICALL Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateForcedCtcFromFloatPcm(
    JNIEnv* env,
    jobject /* this */,
    jstring jModelPath,
    jstring jWindowText,
    jfloatArray jSamples,
    jint jSampleRate,
    jstring jGranularity,
    jstring jLanguage,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  try {
    if (!jModelPath || !jWindowText || !jSamples) {
      throw std::runtime_error("ALIGNMENT_FORCED_CTC_FAILED: null argument");
    }

    const std::string modelPath = JStringToUtf8(env, jModelPath);
    const std::string windowText = JStringToUtf8(env, jWindowText);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string language = JStringToUtf8(env, jLanguage);
    const std::string vocabPath = JStringToUtf8(env, jVocabPath);
    const std::string provider = JStringToUtf8(env, jProvider);

    if (modelPath.empty()) {
      throw std::runtime_error("ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required");
    }

    const jsize n = env->GetArrayLength(jSamples);
    if (n <= 0) {
      throw std::runtime_error("ALIGNMENT_FORCED_CTC_FAILED: samples array is empty");
    }
    std::vector<float> samples(static_cast<size_t>(n));
    env->GetFloatArrayRegion(jSamples, 0, n, samples.data());

    auto result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
        modelPath,
        windowText,
        samples.data(),
        samples.size(),
        static_cast<int32_t>(jSampleRate),
        granularity,
        language,
        vocabPath,
        provider,
        static_cast<int32_t>(jNumThreads),
        &providerInfo);

    StoreProviderOut(env, jProviderOut, providerInfo);

    return ForcedCtcResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the report and the exception follow after the chain.
  } catch (const std::exception& e) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(
        env,
        WithAlignmentCodePrefix(e.what(), "ALIGNMENT_FORCED_CTC_FAILED").c_str());
    return nullptr;
  } catch (...) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, "ALIGNMENT_NATIVE_UNKNOWN: forced CTC alignment failed");
    return nullptr;
  }
  // The out-of-memory catch has unwound: the buffers it held are free, so the report can go out.
  StoreProviderOut(env, jProviderOut, providerInfo);
  ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: forced CTC alignment out of memory");
  return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateFromBuffer(
    JNIEnv* env,
    jobject /* this */,
    jstring jModelPath,
    jstring jText,
    jstring jBufferId,
    jint jStartSample,
    jint jEndSampleExclusive,
    jint jSampleRate,
    jstring jGranularity,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jstring jTextBufferId,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  try {
    if (!jModelPath || !jBufferId) {
      throw std::runtime_error("ALIGNMENT_NATIVE_ACCURATE_FAILED: null argument");
    }
    const std::string modelPath = JStringToUtf8(env, jModelPath);
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string vocabPath = JStringToUtf8(env, jVocabPath);
    const std::string provider = JStringToUtf8(env, jProvider);
    if (modelPath.empty()) {
      throw std::runtime_error("ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required");
    }

    PaOfflineSampleView view;
    std::string errCode;
    std::string errMsg;
    if (!JniAcquireOfflinePcm(env, jBufferId, jStartSample, jEndSampleExclusive, &view, &errCode,
                              &errMsg)) {
      throw std::runtime_error(
          std::string("ALIGNMENT_NATIVE_ACCURATE_FAILED: ") +
          (errMsg.empty() ? errCode : errMsg));
    }
    if (view.count == 0 || view.data == nullptr) {
      throw std::runtime_error("ALIGNMENT_NATIVE_ACCURATE_FAILED: samples array is empty");
    }
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw std::runtime_error(
          "ALIGNMENT_ANCHOR_OUT_OF_RANGE: sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateFromPcm(
        modelPath,
        text,
        view.data,
        view.count,
        view.sampleRate,
        granularity,
        vocabPath,
        provider,
        static_cast<int32_t>(jNumThreads),
        &providerInfo);
    StoreProviderOut(env, jProviderOut, providerInfo);
    return AlignmentResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the report and the exception follow after the chain.
  } catch (const std::exception& e) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(
        env,
        WithAlignmentCodePrefix(e.what(), "ALIGNMENT_NATIVE_ACCURATE_FAILED").c_str());
    return nullptr;
  } catch (...) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, "ALIGNMENT_NATIVE_UNKNOWN: Accurate alignment (PCM) failed");
    return nullptr;
  }
  // The out-of-memory catch has unwound: the buffers it held are free, so the report can go out.
  StoreProviderOut(env, jProviderOut, providerInfo);
  ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: native accurate alignment out of memory");
  return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateForcedCtcFromBuffer(
    JNIEnv* env,
    jobject /* this */,
    jstring jModelPath,
    jstring jWindowText,
    jstring jBufferId,
    jint jStartSample,
    jint jEndSampleExclusive,
    jint jSampleRate,
    jstring jGranularity,
    jstring jLanguage,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  try {
    if (!jModelPath || !jWindowText || !jBufferId) {
      throw std::runtime_error("ALIGNMENT_FORCED_CTC_FAILED: null argument");
    }
    const std::string modelPath = JStringToUtf8(env, jModelPath);
    const std::string windowText = JStringToUtf8(env, jWindowText);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string language = JStringToUtf8(env, jLanguage);
    const std::string vocabPath = JStringToUtf8(env, jVocabPath);
    const std::string provider = JStringToUtf8(env, jProvider);
    if (modelPath.empty()) {
      throw std::runtime_error("ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required");
    }

    PaOfflineSampleView view;
    std::string errCode;
    std::string errMsg;
    if (!JniAcquireOfflinePcm(env, jBufferId, jStartSample, jEndSampleExclusive, &view, &errCode,
                              &errMsg)) {
      throw std::runtime_error(
          std::string("ALIGNMENT_FORCED_CTC_FAILED: ") + (errMsg.empty() ? errCode : errMsg));
    }
    if (view.count == 0 || view.data == nullptr) {
      throw std::runtime_error("ALIGNMENT_FORCED_CTC_FAILED: samples array is empty");
    }
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw std::runtime_error(
          "ALIGNMENT_ANCHOR_OUT_OF_RANGE: sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
        modelPath,
        windowText,
        view.data,
        view.count,
        view.sampleRate,
        granularity,
        language,
        vocabPath,
        provider,
        static_cast<int32_t>(jNumThreads),
        &providerInfo);
    StoreProviderOut(env, jProviderOut, providerInfo);
    return ForcedCtcResultToJavaHashMap(env, result);
  } catch (const std::bad_alloc&) {
    // Nothing is allocated in here; the report and the exception follow after the chain.
  } catch (const std::exception& e) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(
        env,
        WithAlignmentCodePrefix(e.what(), "ALIGNMENT_FORCED_CTC_FAILED").c_str());
    return nullptr;
  } catch (...) {
    StoreProviderOut(env, jProviderOut, providerInfo);
    ThrowRuntimeException(env, "ALIGNMENT_NATIVE_UNKNOWN: forced CTC alignment failed");
    return nullptr;
  }
  // The out-of-memory catch has unwound: the buffers it held are free, so the report can go out.
  StoreProviderOut(env, jProviderOut, providerInfo);
  ThrowRuntimeException(env, "ALIGNMENT_OUT_OF_MEMORY: forced CTC alignment out of memory");
  return nullptr;
}
