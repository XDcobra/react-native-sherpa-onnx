/**
 * JNI bridge for shared alignment engine (proportional / estimated / accurate).
 */

#include "alignment/AlignmentJsValue.h"
#include "alignment/AlignmentOfflineInput.h"
#include "alignment/alignment-options.h"
#include <jni.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <exception>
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
#include "jni/jni_result.h"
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

std::vector<int32_t> JIntArrayToVector(JNIEnv* env, jintArray array) {
  if (array == nullptr) {
    return {};
  }
  const jsize n = env->GetArrayLength(array);
  if (env->ExceptionCheck() || n <= 0) {
    return {};
  }
  std::vector<jint> tmp(static_cast<size_t>(n));
  env->GetIntArrayRegion(array, 0, n, tmp.data());
  if (env->ExceptionCheck()) return {};
  std::vector<int32_t> out;
  out.reserve(static_cast<size_t>(n));
  for (jint v : tmp) {
    out.push_back(static_cast<int32_t>(v));
  }
  return out;
}

// Match the iOS PCM option error without changing inference failures.
std::string NormalizePcmGranularity(const std::string& raw) {
  try {
    return sherpaonnx::alignment::NormalizeAlignmentGranularity(raw);
  } catch (const std::invalid_argument& e) {
    throw SoCodedError("ALIGNMENT_NATIVE_UNKNOWN", e.what());
  }
}

std::vector<int32_t> ReadSampleCounts(JNIEnv* env, jdoubleArray array) {
  using namespace sherpaonnx::alignment;
  if (array == nullptr) {
    throw SoCodedError("ALIGNMENT_CHUNKS_MISSING", kMissingSegmentSampleCounts);
  }
  const jsize size = env->GetArrayLength(array);
  if (env->ExceptionCheck() || size <= 0) return {};
  std::vector<int32_t> counts;
  counts.reserve(static_cast<size_t>(size));
  jdouble values[128];
  for (jsize offset = 0; offset < size;) {
    const jsize count = std::min<jsize>(128, size - offset);
    env->GetDoubleArrayRegion(array, offset, count, values);
    if (env->ExceptionCheck()) return {};
    for (jsize i = 0; i < count; ++i) counts.push_back(SanitizeSampleCount(values[i]));
    offset += count;
  }
  return counts;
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

void AcquireAlignAudio(JNIEnv* env, jstring bufferId, bool wholeBuffer, double start,
                       double count, jint sampleRate, PaOfflineSampleView* view) {
  using namespace sherpaonnx::alignment;
  const auto id = JStringToUtf8(env, bufferId);
  if (env->ExceptionCheck()) return;
  const int end = wholeBuffer ? -1 : ValidatePcmSlice(id, start, count);
  const SoError err = AcquireAlignmentAudio(id, wholeBuffer ? -1 : static_cast<int>(start), end, view);
  if (err) throw SoCodedError(err);
  if (sampleRate > 0 && view->sampleRate != sampleRate) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "sampleRate mismatch for pcm slice.");
  }
}

std::string ResolveAlignText(JNIEnv* env, jstring jText, jstring jTextBufferId) {
  const std::string textId = JStringToUtf8(env, jTextBufferId);
  if (env->ExceptionCheck()) return {};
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
      [](const Config& config, const Result& r, const std::string& id) {
        return sherpaonnx::BuildAlignmentInitJsValue(r, config, id);
      });
}

// The existing instance check also prepares the options for Kotlin's offline dispatch.
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeCheckInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring mode, jstring granularity) {
  auto lease = AcquireOrThrow(env, instanceId);
  if (!lease || mode == nullptr) return nullptr;
  try {
    const auto rawMode = JStringToUtf8(env, mode);
    if (env->ExceptionCheck()) return nullptr;
    const auto rawGranularity = JStringToUtf8(env, granularity);
    if (env->ExceptionCheck()) return nullptr;
    std::string normalizedMode;
    std::string normalizedGranularity;
    std::string optionError;
    try {
      normalizedMode = sherpaonnx::alignment::NormalizeAlignmentMode(rawMode);
      normalizedGranularity = sherpaonnx::alignment::NormalizeAlignmentGranularity(rawGranularity);
    } catch (const std::invalid_argument& e) {
      // Kotlin reports the option error after checking the buffers, as on iOS.
      optionError = e.what();
    }
    auto stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr) return nullptr;
    auto result = env->NewObjectArray(3, stringClass, nullptr);
    if (result == nullptr) return nullptr;
    const std::string* fields[] = {&normalizedMode, &normalizedGranularity, &optionError};
    for (jsize i = 0; i < 3; ++i) {
      auto value = env->NewStringUTF(fields[i]->c_str());
      if (value == nullptr) return nullptr;
      env->SetObjectArrayElement(result, i, value);
      env->DeleteLocalRef(value);
      if (env->ExceptionCheck()) return nullptr;
    }
    return result;
  } catch (const std::bad_alloc&) {
    sherpaonnx::JniThrowCoded(env, kAlignmentCodes.outOfMemory, "alignment options out of memory");
    return nullptr;
  }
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
  sherpaonnx::JniShutdownAll(ALIGNMENT_JNI_TAG, g_alignment);
}

// VAD anchors live in the platform segment registry. Convert the whole mapped batch once,
// keeping anchor indices private and counting only the records that will be written.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeVadAlignmentResult(
    JNIEnv* env, jclass, jstring jOutputId, jstring jGranularity, jobjectArray groups, jintArray mappedCounts) {
  return sherpaonnx::JniResult(env, "Alignment", [&]() -> so::Value {
    using so::Value;
    const auto id = JStringToUtf8(env, jOutputId);
    if (env->ExceptionCheck()) return {};
    const auto granularity = JStringToUtf8(env, jGranularity);
    if (env->ExceptionCheck()) return {};
    const auto counts = JIntArrayToVector(env, mappedCounts);
    if (env->ExceptionCheck()) return {};
    const auto n = env->GetArrayLength(groups);
    if (env->ExceptionCheck()) return {};
    if (counts.size() != static_cast<size_t>(n)) throw std::invalid_argument("VAD anchor count mismatch");
    size_t units = 0;
    size_t unmapped = 0;
    for (const auto count : counts) {
      if (count < 0) throw std::invalid_argument("Invalid VAD mapped unit count");
      units += count;
      if (!count) ++unmapped;
    }
    auto rows = Value::MakeArray();
    rows.Reserve(counts.size() - unmapped);
    for (jsize i = 0; i < n; ++i) {
      if (!counts[i]) continue;
      auto group = static_cast<jstring>(env->GetObjectArrayElement(groups, i));
      if (env->ExceptionCheck() || !group) {
        if (group) env->DeleteLocalRef(group);
        throw std::runtime_error("Missing VAD text group");
      }
      auto text = JStringToUtf8(env, group);
      env->DeleteLocalRef(group);
      if (env->ExceptionCheck()) return {};
      if (text.empty()) continue;
      auto row = Value::MakeMap();
      row.Set("anchorIndex", Value::Int(i));
      row.Set("payload", sherpaonnx::BuildVadAlignmentSegmentJsValue(
          text, granularity, units, counts.size(), counts[i], unmapped));
      rows.Push(std::move(row));
    }
    auto out = sherpaonnx::BuildAlignmentWrittenJsValue(id, rows.AsArray().size());
    out.Set("segmentsToWrite", std::move(rows));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_alignment_facade_SherpaOnnxAlignmentHelper_nativeAlignProportional(
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jint jTotalSamples, jint jSampleRate,
    jstring jGranularity, jstring jTextBufferId, jstring jOutputId) {
  // The instance first (blank id, no usable engine: coded), under a lease for the whole run (the
  // engine may have no model: proportional needs none).
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    if (env->ExceptionCheck()) return nullptr;
    const std::string granularity = JStringToUtf8(env, jGranularity);
    if (env->ExceptionCheck()) return nullptr;
    auto result = sherpa_onnx::alignment::AlignProportional(
        text,
        static_cast<int32_t>(jTotalSamples),
        static_cast<int32_t>(jSampleRate),
        granularity);
    const auto outputId = JStringToUtf8(env, jOutputId);
    if (env->ExceptionCheck()) return nullptr;
    return sherpaonnx::JniResult(env, [&] {
      return sherpaonnx::BuildAlignmentResultValue(result, outputId, granularity, "proportional");
    });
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
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jdoubleArray jSegmentSampleCounts,
    jdouble jSampleRate, jstring jGranularity, jstring jTextBufferId, jstring jOutputId) {
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    if (env->ExceptionCheck()) return nullptr;
    const std::string granularity = JStringToUtf8(env, jGranularity);
    if (env->ExceptionCheck()) return nullptr;
    const std::vector<int32_t> counts = ReadSampleCounts(env, jSegmentSampleCounts);
    if (env->ExceptionCheck()) return nullptr;

    auto result = sherpa_onnx::alignment::AlignEstimated(
        text,
        counts,
        sherpaonnx::alignment::SanitizeSampleCount(jSampleRate),
        granularity);
    const auto outputId = JStringToUtf8(env, jOutputId);
    if (env->ExceptionCheck()) return nullptr;
    return sherpaonnx::JniResult(env, [&] {
      return sherpaonnx::BuildAlignmentResultValue(result, outputId, granularity, "estimated");
    });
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
    JNIEnv* env, jclass /* clazz */, jstring jInstanceId, jstring jText, jstring jBufferId,
    jboolean jWholeBuffer, jdouble jStartSample, jdouble jSampleCount, jint jSampleRate,
    jstring jGranularity, jstring jTextBufferId, jstring jOutputId) {
  // One lease for the whole run: the model check, the buffer reads and the align call.
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    if (!jBufferId) {
      throw SoCodedError("ALIGNMENT_NATIVE_ACCURATE_FAILED", "null argument");
    }
    // ALIGNMENT_MODEL_MISSING when the engine was created without a model.
    auto& session = engine->RequireSession();
    const auto rawGranularity = JStringToUtf8(env, jGranularity);
    if (env->ExceptionCheck()) return nullptr;
    const auto granularity = jWholeBuffer ? rawGranularity :
        NormalizePcmGranularity(rawGranularity);

    // The audio first, then the text (the one order of the offline runs).
    PaOfflineSampleView view;
    AcquireAlignAudio(env, jBufferId, jWholeBuffer, jStartSample, jSampleCount, jSampleRate, &view);
    if (env->ExceptionCheck()) return nullptr;
    const std::string text = ResolveAlignText(env, jText, jTextBufferId);
    if (env->ExceptionCheck()) return nullptr;

    auto result = sherpa_onnx::alignment::AlignAccurateFromPcm(
        session, text, view.data, view.count, view.sampleRate, granularity);
    const auto outputId = JStringToUtf8(env, jOutputId);
    if (env->ExceptionCheck()) return nullptr;
    return sherpaonnx::JniResult(env, [&] {
      return sherpaonnx::BuildAlignmentResultValue(result, outputId, granularity, "accurate");
    });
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
    jdouble jStartSample, jdouble jSampleCount, jint jSampleRate, jstring jGranularity, jstring jLanguage) {
  AlignmentLease engine = AcquireOrThrow(env, jInstanceId);
  if (!engine) return nullptr;
  try {
    if (!jWindowText || !jBufferId) {
      throw SoCodedError("ALIGNMENT_FORCED_CTC_FAILED", "null argument");
    }
    auto& session = engine->RequireSession();
    const std::string windowText = JStringToUtf8(env, jWindowText);
    if (env->ExceptionCheck()) return nullptr;
    const auto rawGranularity = JStringToUtf8(env, jGranularity);
    if (env->ExceptionCheck()) return nullptr;
    auto granularity = NormalizePcmGranularity(rawGranularity);
    if (granularity == "character") granularity = "word";
    const std::string language = JStringToUtf8(env, jLanguage);
    if (env->ExceptionCheck()) return nullptr;

    PaOfflineSampleView view;
    AcquireAlignAudio(env, jBufferId, false, jStartSample, jSampleCount, jSampleRate, &view);
    if (env->ExceptionCheck()) return nullptr;

    auto result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
        session, windowText, view.data, view.count, view.sampleRate, granularity, language);
    return sherpaonnx::JniResult(env, [&] { return sherpaonnx::BuildForcedCtcResultValue(result); });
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
