/**
 * JNI bridge for shared alignment engine (proportional / estimated / accurate).
 */

#include <jni.h>

#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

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

namespace {

// What creating the alignment session reports about its provider, into the caller's String[2]:
// [0] the execution provider, [1] the attempt report JSON ("" when the creation never reached the
// attempt list). Called on success and after every catch has unwound, before the Java exception
// is thrown (a JNI call with an exception pending is not allowed). An out-of-memory catch only
// sets a flag: no Java string is allocated inside it. Paths and ONNX Runtime messages are not
// Modified UTF-8, hence NewJStringUtf8.
void StoreProviderOut(JNIEnv* env, jobjectArray out,
                      const sherpa_onnx::ctc_alignment::ProviderInfo& info) noexcept {
  // Never throws and never leaves a Java exception pending: a failed allocation (here or in
  // NewString) drops the report and keeps the error the caller is about to throw.
  try {
    if (out == nullptr || env->GetArrayLength(out) < 2) return;
    const std::string* values[2] = {&info.execution_provider, &info.report};
    for (jsize i = 0; i < 2; ++i) {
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

// An offline buffer without samples: the whole buffer is ALIGNMENT_BUFFER_EMPTY, an empty
// slice is outside the buffer (ALIGNMENT_ANCHOR_OUT_OF_RANGE), as on iOS.
[[noreturn]] void ThrowEmptyAudio(jint startSample) {
  if (startSample < 0) {
    throw SoCodedError("ALIGNMENT_BUFFER_EMPTY", "Offline audio buffer is empty");
  }
  throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                     "failed to resolve pcm slice from offline buffer.");
}

// A failed offline audio view of a run: missing is ALIGNMENT_BUFFER_NOT_FOUND, a file
// changed in place or a bad range keep their audio code (as on iOS).
[[noreturn]] void ThrowAudioViewFailure(JNIEnv* env, jstring bufferId, const std::string& code,
                                        const std::string& message) {
  const SoError err = so_offline_audio_view_error("ALIGNMENT_BUFFER_NOT_FOUND",
                                                  JniOfflineBufferId(env, bufferId), code, message);
  throw SoCodedError(err.code, err.message);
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

// Registers the engine `instanceId`. With a model path it builds the engine's session (the
// model, under the provider attempt list) and throws when that fails: NativeOutOfMemoryException
// when out of memory, else NativeCodedException with its code (ALIGNMENT_OPTIONS_INVALID,
// ALIGNMENT_PROVIDER_FAILED, ALIGNMENT_INIT_FAILED) and the message apart. `providerOut`
// ([0] execution provider, [1] attempt report) is filled on success and on failure. Without a
// model path the engine runs the modes that need none.
extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeCreateAlignment(
    JNIEnv* env,
    jobject /* this */,
    jstring jInstanceId,
    jstring jModelPath,
    jstring jVocabPath,
    jstring jProvider,
    jint jNumThreads,
    jobjectArray jProviderOut) {
  sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
  std::string failure;
  std::string failureCode;
  bool outOfMemory = false;
  try {
    const std::string instanceId = JStringToUtf8(env, jInstanceId);
    const std::string modelPath = JStringToUtf8(env, jModelPath);
    std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
    if (!modelPath.empty()) {
      session = sherpa_onnx::alignment::CreateAlignmentSession(
          modelPath,
          JStringToUtf8(env, jVocabPath),
          JStringToUtf8(env, jProvider),
          static_cast<int32_t>(jNumThreads),
          &providerInfo);
    }
    sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Add(
        instanceId, std::move(session));
  } catch (const std::bad_alloc&) {
    outOfMemory = true;
  } catch (const SoCodedError& e) {
    failureCode = e.code();
    failure = e.what();
  } catch (const std::exception& e) {
    SplitProviderFailure(e.what(), &failureCode, &failure);
    if (failureCode.empty()) failureCode = "ALIGNMENT_INIT_FAILED";
  } catch (...) {
    failureCode = "ALIGNMENT_INIT_FAILED";
    failure = "alignment model creation failed";
  }
  // The catch has unwound: the buffers it held are free, so the report can go out.
  StoreProviderOut(env, jProviderOut, providerInfo);
  if (outOfMemory) {
    sherpaonnx::JniThrowOutOfMemory(env, "alignment model out of memory");
  } else if (!failureCode.empty()) {
    // ALIGNMENT_OPTIONS_INVALID, ALIGNMENT_INIT_FAILED or a provider code: code and message apart.
    sherpaonnx::JniThrowCoded(env, failureCode.c_str(), failure);
  }
}

// Frees the engine's session once the last run that holds it is done.
extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeDestroyAlignment(
    JNIEnv* env,
    jobject /* this */,
    jstring jInstanceId) {
  try {
    sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Remove(
        JStringToUtf8(env, jInstanceId));
  } catch (...) {
  }
}

namespace {

// The engine's session, or a thrown ALIGNMENT_DESTROYED (unknown instance) / ALIGNMENT_MODEL_MISSING
// (the engine was created without a model).
std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> AcquireSession(
    JNIEnv* env, jstring jInstanceId) {
  std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
  if (!sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Lookup(
          JStringToUtf8(env, jInstanceId), &session)) {
    throw SoCodedError("ALIGNMENT_DESTROYED", "the alignment engine has been destroyed.");
  }
  if (!session) {
    throw SoCodedError("ALIGNMENT_MODEL_MISSING",
                       "this alignment engine was created without a model.");
  }
  return session;
}

}  // namespace

extern "C" JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateFromBuffer(
    JNIEnv* env,
    jobject /* this */,
    jstring jInstanceId,
    jstring jText,
    jstring jBufferId,
    jint jStartSample,
    jint jEndSampleExclusive,
    jint jSampleRate,
    jstring jGranularity,
    jstring jTextBufferId) {
  try {
    if (!jBufferId) {
      throw SoCodedError("ALIGNMENT_NATIVE_ACCURATE_FAILED", "null argument");
    }
    auto session = AcquireSession(env, jInstanceId);
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    const std::string granularity = JStringToUtf8(env, jGranularity);

    PaOfflineSampleView view;
    std::string errCode;
    std::string errMsg;
    if (!JniAcquireOfflinePcm(env, jBufferId, jStartSample, jEndSampleExclusive, &view, &errCode,
                              &errMsg)) {
      ThrowAudioViewFailure(env, jBufferId, errCode, errMsg);
    }
    if (view.count == 0 || view.data == nullptr) {
      ThrowEmptyAudio(jStartSample);
    }
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateFromPcm(
        *session, text, view.data, view.count, view.sampleRate, granularity);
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

extern "C" JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignAccurateForcedCtcFromBuffer(
    JNIEnv* env,
    jobject /* this */,
    jstring jInstanceId,
    jstring jWindowText,
    jstring jBufferId,
    jint jStartSample,
    jint jEndSampleExclusive,
    jint jSampleRate,
    jstring jGranularity,
    jstring jLanguage) {
  try {
    if (!jWindowText || !jBufferId) {
      throw SoCodedError("ALIGNMENT_FORCED_CTC_FAILED", "null argument");
    }
    auto session = AcquireSession(env, jInstanceId);
    const std::string windowText = JStringToUtf8(env, jWindowText);
    const std::string granularity = JStringToUtf8(env, jGranularity);
    const std::string language = JStringToUtf8(env, jLanguage);

    PaOfflineSampleView view;
    std::string errCode;
    std::string errMsg;
    if (!JniAcquireOfflinePcm(env, jBufferId, jStartSample, jEndSampleExclusive, &view, &errCode,
                              &errMsg)) {
      ThrowAudioViewFailure(env, jBufferId, errCode, errMsg);
    }
    if (view.count == 0 || view.data == nullptr) {
      ThrowEmptyAudio(jStartSample);
    }
    if (jSampleRate > 0 && view.sampleRate != static_cast<int>(jSampleRate)) {
      throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "sampleRate mismatch for pcm slice.");
    }

    auto result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
        *session, windowText, view.data, view.count, view.sampleRate, granularity, language);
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
