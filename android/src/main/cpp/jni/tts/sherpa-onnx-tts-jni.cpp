#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-generation-options.h"
#include "sherpa-onnx-tts-init.h"
#include "OptionMap.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"
#include "ort/NativeRunGuard.h"
#include "jni/jni_engine_registry.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-path-fill.h"
#include "jni/offline_pcm_view.h"
#include "jni/jni_native_guard.h"
#include "TextRegistry.h"

#include <android/log.h>
#include <jni.h>

#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <exception>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_option_map.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;
using sherpaonnx::JStringToUtf8;
using sherpaonnx::JavaHashMapToStringMap;

#define TTS_JNI_TAG "SherpaOnnx:tts"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TTS_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, TTS_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every entry point below
// holds a lease while it touches the engine. A batch or streamed synthesis holds one for the
// whole run, a live pipeline segment for one call.
sherpaonnx::SoEngineRegistry<sherpaonnx::TtsWrapper> g_tts;
using TtsLease = sherpaonnx::SoEngineLease<sherpaonnx::TtsWrapper>;

// Reference audio of a live pipeline held for the whole run (the same as the iOS worker, which keeps
// the view in its options): id -> the acquired view (its entry keeps the PCM alive even when the
// buffer id is released meanwhile). A lookup copies the shared view under the lock, so a release
// from another thread never frees PCM under a running segment.
std::mutex g_referenceMutex;
std::unordered_map<jlong, std::shared_ptr<PaOfflineSampleView>> g_references;
jlong g_nextReference = 1;

/** Throws the coded error of a failure (the TTS code row); returns false then. */
bool ThrowIfFailed(JNIEnv* env, const sherpaonnx::SoInitError& error) {
  if (!error.failed()) return true;
  sherpaonnx::JniThrowCoded(env, sherpaonnx::kTtsCodes.codeFor(error.kind), error.message);
  return false;
}

/** The lease of `instanceId`, or none after throwing TTS_INVALID_ARGUMENT / TTS_INSTANCE_NOT_FOUND. */
TtsLease AcquireOrThrow(JNIEnv* env, jstring instanceId) {
  const std::string id = JStringToUtf8(env, instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  TtsLease lease = g_tts.acquire(id, &status);
  if (!lease) ThrowIfFailed(env, sherpaonnx::SoRegistryError(status, "TTS", id));
  return lease;
}

bool PutInt(JNIEnv* env, jobject map, jmethodID putId, const char* key, jint value) {
  jclass intClass = env->FindClass("java/lang/Integer");
  if (!intClass) return false;
  jmethodID valueOf = env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  jobject boxed = valueOf ? env->CallStaticObjectMethod(intClass, valueOf, value) : nullptr;
  env->DeleteLocalRef(intClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

/** The detected models of an init as a java.util.ArrayList of { type, modelDir } maps. */
jobject DetectedModelList(JNIEnv* env, const std::vector<sherpaonnx::DetectedModel>& models) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID init = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID add = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject list = (init && add) ? env->NewObject(listClass, init) : nullptr;
  env->DeleteLocalRef(listClass);
  if (!list) return nullptr;
  for (const auto& model : models) {
    jmethodID mapPut = nullptr;
    jobject entry = NewHashMap(env, &mapPut);
    if (!entry) continue;
    sherpaonnx::PutString(env, entry, mapPut, "type", model.type);
    sherpaonnx::PutString(env, entry, mapPut, "modelDir", model.modelDir);
    env->CallBooleanMethod(list, add, entry);
    env->DeleteLocalRef(entry);
  }
  return list;
}

/** What a successful init or update reports back (read from the engine before it is published). */
struct LoadedInfo {
  int32_t sampleRate = 0;
  int32_t numSpeakers = 0;
};

jobject InitResultMap(JNIEnv* env, const sherpaonnx::SoInitError& error, const sherpaonnx::TtsInitializeResult& load,
                      const sherpaonnx::TtsEngineConfig& config, const LoadedInfo& info) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", !error.failed());
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", load.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", load.providerReport);
  if (error.failed()) {
    sherpaonnx::PutString(env, map, mapPut, "code", sherpaonnx::kTtsCodes.codeFor(error.kind));
    sherpaonnx::PutString(env, map, mapPut, "error", error.message);
    return map;
  }
  sherpaonnx::PutBoolean(env, map, mapPut, "acceptsText", load.acceptsText);
  PutInt(env, map, mapPut, "sampleRate", info.sampleRate);
  PutInt(env, map, mapPut, "numSpeakers", info.numSpeakers);
  if (jobject models = DetectedModelList(env, config.detectedModels)) {
    jstring key = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, key, models);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(models);
  }
  return map;
}

/**
 * The registry re-init of a resolved config: busy check, close, `quiesce.run()` stops the live
 * pipeline of the id (no quiesce for an update: the caller refused it while a pipeline runs),
 * drain, release the old engine, then load under the feature load mutex.
 */
sherpaonnx::SoInitError ReinitEngine(JNIEnv* env, const std::string& id, const sherpaonnx::TtsEngineConfig& config,
                                     jobject quiesce, sherpaonnx::TtsInitializeResult* load, LoadedInfo* info) {
  return sherpaonnx::SoReinitGuarded(
      g_tts, "TTS", id,
      [&](sherpaonnx::TtsWrapper& engine) {
        *load = engine.initialize(config);
        if (load->success) {
          info->sampleRate = engine.getSampleRate();
          info->numSpeakers = engine.getNumSpeakers();
        }
        return load->success;
      },
      [&] {
        if (quiesce != nullptr) sherpaonnx::JniRunRunnable(env, quiesce);
      },
      [&] { return sherpaonnx::TtsLoadError(*load); });
}

jobject AudioResultToMap(JNIEnv* env,
                         const sherpaonnx::TtsWrapper::AudioResult& audio) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  const bool ok = !audio.samples.empty() && audio.sampleRate > 0;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", ok);
  if (!ok) {
    // Fallback for paths that set no reason (should not happen).
    const sherpaonnx::TtsGenerateError fallback = {
        sherpaonnx::kTtsErrorEmptyOutput, "TTS generated empty audio"};
    sherpaonnx::PutString(env, map, mapPut, "errorCode",
                          audio.errorCode.empty() ? fallback.code : audio.errorCode);
    sherpaonnx::PutString(env, map, mapPut, "error",
                          audio.errorMessage.empty() ? fallback.message : audio.errorMessage);
    return map;
  }
  jfloatArray samples =
      env->NewFloatArray(static_cast<jsize>(audio.samples.size()));
  if (samples) {
    env->SetFloatArrayRegion(samples, 0,
                             static_cast<jsize>(audio.samples.size()),
                             audio.samples.data());
    jstring key = env->NewStringUTF("samples");
    env->CallObjectMethod(map, mapPut, key, samples);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(samples);
  }
  jclass intClass = env->FindClass("java/lang/Integer");
  jmethodID valueOf =
      env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, audio.sampleRate);
  jstring rateKey = env->NewStringUTF("sampleRate");
  env->CallObjectMethod(map, mapPut, rateKey, boxed);
  env->DeleteLocalRef(rateKey);
  env->DeleteLocalRef(boxed);
  env->DeleteLocalRef(intClass);
  return map;
}

std::vector<std::vector<int32_t>> ParsePhonemes(JNIEnv* env,
                                                jobjectArray outer) {
  std::vector<std::vector<int32_t>> out;
  if (outer == nullptr) return out;
  const jsize n = env->GetArrayLength(outer);
  out.reserve(static_cast<size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    auto inner = static_cast<jintArray>(env->GetObjectArrayElement(outer, i));
    std::vector<int32_t> row;
    if (inner != nullptr) {
      const jsize m = env->GetArrayLength(inner);
      row.resize(static_cast<size_t>(m));
      if (m > 0) {
        env->GetIntArrayRegion(inner, 0, m, row.data());
      }
      env->DeleteLocalRef(inner);
    }
    out.push_back(std::move(row));
  }
  return out;
}

std::vector<std::vector<std::string>> ParseTokens(JNIEnv* env,
                                                  jobjectArray outer) {
  std::vector<std::vector<std::string>> out;
  if (outer == nullptr) return out;
  const jsize n = env->GetArrayLength(outer);
  out.reserve(static_cast<size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    auto inner = static_cast<jobjectArray>(env->GetObjectArrayElement(outer, i));
    std::vector<std::string> row;
    if (inner != nullptr) {
      const jsize m = env->GetArrayLength(inner);
      row.reserve(static_cast<size_t>(m));
      for (jsize j = 0; j < m; ++j) {
        auto js = static_cast<jstring>(env->GetObjectArrayElement(inner, j));
        row.push_back(JStringToUtf8(env, js));
        if (js) env->DeleteLocalRef(js);
      }
      env->DeleteLocalRef(inner);
    }
    out.push_back(std::move(row));
  }
  return out;
}

std::string ResolveTtsText(JNIEnv* env, jstring text, jstring textBufferId,
                           std::string* error) {
  const std::string textId = JStringToUtf8(env, textBufferId);
  if (!textId.empty()) {
    TxtOfflineTextView view;
    std::string errCode;
    std::string errMsg;
    // Allow empty for phoneme-only generation.
    if (!txt_acquire_offline_text_view(textId, /*allowEmpty=*/true, &view,
                                       &errCode, &errMsg)) {
      if (error) *error = errMsg.empty() ? "Text buffer not found" : errMsg;
      return {};
    }
    if (view.bytes == 0 || view.data == nullptr) {
      return {};
    }
    return std::string(view.data, view.bytes);
  }
  return JStringToUtf8(env, text);
}

struct ProgressBridge {
  JNIEnv* env = nullptr;
  jobject callback = nullptr;
  jmethodID onProgress = nullptr;
  /** The run of this generation: a stop (destroy / re-init quiesce) ends it at the next chunk. */
  const sherpaonnx::so_run::RunGuard* run = nullptr;
};

int32_t InvokeProgress(ProgressBridge* bridge, float progress) {
  if (bridge != nullptr && bridge->run != nullptr && bridge->run->IsStopped()) return 0;
  if (bridge == nullptr || bridge->env == nullptr || bridge->callback == nullptr ||
      bridge->onProgress == nullptr) {
    return 1;
  }
  const jint cont =
      bridge->env->CallIntMethod(bridge->callback, bridge->onProgress, progress);
  if (bridge->env->ExceptionCheck()) {
    bridge->env->ExceptionClear();
    return 0;
  }
  return cont == 0 ? 0 : 1;
}

bool ResolveProgressBridge(JNIEnv* env, jobject progressCallback,
                           ProgressBridge* out) {
  if (out == nullptr) return false;
  *out = ProgressBridge{};
  if (progressCallback == nullptr) return true;
  jclass cls = env->GetObjectClass(progressCallback);
  if (!cls) return false;
  jmethodID mid = env->GetMethodID(cls, "onProgress", "(F)I");
  env->DeleteLocalRef(cls);
  if (!mid) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return false;
  }
  out->env = env;
  out->callback = progressCallback;
  out->onProgress = mid;
  return true;
}

sherpaonnx::TtsWrapper::AudioResult GenerateCollecting(
    sherpaonnx::TtsWrapper& engine,
    const std::string& text,
    int32_t sid,
    float speed,
    const std::optional<sherpaonnx::VoiceCloneOptions>& cloning,
    ProgressBridge* bridge) {
  sherpaonnx::TtsWrapper::AudioResult result;
  result.sampleRate = 0;

  std::vector<float> samples;
  samples.reserve(16000);
  auto streamCb = [&](const float* chunk, int32_t n, float progress) -> int32_t {
    if (chunk != nullptr && n > 0) {
      samples.insert(samples.end(), chunk, chunk + n);
    }
    return InvokeProgress(bridge, progress);
  };

  // The chunks drive progress; the result is the model's complete audio, which keeps
  // the pauses between sentences and silence scaling the chunks lack.
  sherpaonnx::TtsWrapper::AudioResult finalAudio;
  finalAudio.sampleRate = 0;
  bool ok = false;
  if (cloning.has_value()) {
    ok = engine.generateStream(text, sid, speed, streamCb, cloning, &finalAudio);
  } else {
    ok = engine.generateStream(text, sid, speed, streamCb, &finalAudio);
  }
  if (ok && !finalAudio.samples.empty() && finalAudio.sampleRate > 0) {
    return finalAudio;
  }
  if (!ok || samples.empty()) {
    // finalAudio carries why the model gave no audio.
    result.errorCode = finalAudio.errorCode;
    result.errorMessage = finalAudio.errorMessage;
    return result;
  }
  result.samples = std::move(samples);
  result.sampleRate = engine.getSampleRate();
  return result;
}

/** The option maps of a generate call (`options`, `extra`) or a thrown TTS_INVALID_ARGUMENT. */
bool ConvertGenerationMaps(JNIEnv* env, jobject options, jobject extra, sherpaonnx::OptionMap* optionMap,
                           sherpaonnx::OptionMap* extraMap) {
  std::string convert;
  if (!sherpaonnx::JavaMapToOptionMap(env, options, optionMap, &convert) ||
      !sherpaonnx::JavaMapToOptionMap(env, extra, extraMap, &convert)) {
    sherpaonnx::JniThrowCoded(env, sherpaonnx::kTtsCodes.invalidArgument, convert);
    return false;
  }
  return true;
}

/** Resolves the generation options of a call on `engine`'s kind, or throws the coded failure. */
bool ResolveGenerationOrThrow(JNIEnv* env, const sherpaonnx::TtsWrapper& engine, jobject options, jobject extra,
                              jboolean live, sherpaonnx::TtsGenerationOptions* out) {
  sherpaonnx::OptionMap optionMap;
  sherpaonnx::OptionMap extraMap;
  if (!ConvertGenerationMaps(env, options, extra, &optionMap, &extraMap)) return false;
  const sherpaonnx::TtsGenerationError error = sherpaonnx::ResolveTtsGenerationOptions(
      optionMap, extraMap, engine.getModelKind(),
      live == JNI_TRUE ? sherpaonnx::TtsGenerationMode::kLivePipeline : sherpaonnx::TtsGenerationMode::kBatch, out);
  if (error.failed()) {
    sherpaonnx::JniThrowCoded(env, error.code.c_str(), error.message);
    return false;
  }
  return true;
}

}  // namespace

extern "C" {

// One call for the whole init. The instance id, the option maps (JavaMapToOptionMap) and the
// whole config (ResolveTtsInit: envelope, rows, detect, lexicon, validate) are resolved first: a
// failure there leaves the old engine untouched. Then the registry re-inits the id (busy check,
// close, `quiesce.run()` stops the live pipeline, drain, release, load; common/init/SoEngineRegistry.h).
// Returns success with what the engine runs with (sampleRate, numSpeakers, acceptsText,
// detectedModels), or `code` (the TTS code row) and `error`; the provider fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options,
    jobject modelPaths, jobject quiesce) try {
  const std::string id = JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  sherpaonnx::TtsEngineConfig config;
  sherpaonnx::TtsInitializeResult load;
  LoadedInfo info;
  if (!error.failed()) {
    sherpaonnx::OptionMap optionMap;
    sherpaonnx::OptionMap pathMap;
    std::string convert;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("options", convert);
    } else if (!sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &convert)) {
      error = sherpaonnx::SoInitError::Invalid("modelPaths", convert);
    } else {
      error = sherpaonnx::ResolveTtsInit(optionMap, pathMap, &config);
    }
  }
  if (!error.failed()) error = ReinitEngine(env, id, config, quiesce, &load, &info);
  if (error.failed()) {
    LOGE("nativeInitialize failed id=%s: %s", id.c_str(), error.message.c_str());
  } else {
    LOGI("nativeInitialize ok id=%s type=%s", id.c_str(), sherpaonnx::TtsModelKindToString(config.kind));
  }
  return InitResultMap(env, error, load, config, info);
} catch (const std::exception& e) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kTtsCodes, sherpaonnx::IsOutOfMemory(e));
} catch (...) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kTtsCodes, false);
}

// updateTtsParams: the noise / length overrides (absent clears, NaN keeps the running value) on
// the request of the running engine, resolved again and re-initialized like an init, but without
// a quiesce: an update never stops a live pipeline (the caller answers TTS_INSTANCE_BUSY while one
// runs on the id), and it waits the bounded drain for a running synthesis, then answers busy. An
// id without a usable engine is TTS_INSTANCE_NOT_FOUND.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeUpdateParams(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject overrides, jboolean pipelineRunning) try {
  const std::string id = JStringToUtf8(env, instanceId);

  sherpaonnx::SoInitError error = sherpaonnx::SoCheckInstanceId(id);
  sherpaonnx::TtsEngineConfig config;
  sherpaonnx::TtsInitializeResult load;
  LoadedInfo info;
  if (!error.failed()) {
    sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
    sherpaonnx::TtsEngineConfig current;
    {
      // The lease only copies what the engine runs with: it ends before the re-init, which
      // waits for every lease of the id.
      TtsLease lease = g_tts.acquire(id, &status);
      if (lease) current = lease->config();
    }
    if (status != sherpaonnx::SoRegistryStatus::kOk) {
      error = sherpaonnx::SoRegistryError(status, "TTS", id);
    } else if (pipelineRunning == JNI_TRUE) {
      // After the instance check: an update never stops a live pipeline.
      error = sherpaonnx::SoInitError::Of(
          sherpaonnx::SoInitErrorKind::kBusy, "instanceId",
          "the TTS instance '" + id + "' is busy: a live pipeline runs on it; stop the pipeline before updating its parameters");
    } else {
      sherpaonnx::OptionMap overrideMap;
      std::string convert;
      if (!sherpaonnx::JavaMapToOptionMap(env, overrides, &overrideMap, &convert)) {
        error = sherpaonnx::SoInitError::Invalid("options", convert);
      } else {
        error = sherpaonnx::ResolveTtsParamsUpdate(current, overrideMap, &config);
      }
    }
  }
  if (!error.failed()) error = ReinitEngine(env, id, config, /*quiesce=*/nullptr, &load, &info);
  if (error.failed()) {
    LOGE("nativeUpdateParams failed id=%s: %s", id.c_str(), error.message.c_str());
  }
  return InitResultMap(env, error, load, config, info);
} catch (const std::exception& e) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kTtsCodes, sherpaonnx::IsOutOfMemory(e));
} catch (...) {
  return sherpaonnx::JniInitExceptionResult(env, sherpaonnx::kTtsCodes, false);
}

// What the engine of an id runs with (sampleRate, numSpeakers, acceptsText, modelType), under a
// lease; throws TTS_INVALID_ARGUMENT / TTS_INSTANCE_NOT_FOUND. The Kotlin side keeps no copy.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeInstanceInfo(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  TtsLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(lease->getSampleRate()));
  PutInt(env, map, mapPut, "numSpeakers", static_cast<jint>(lease->getNumSpeakers()));
  sherpaonnx::PutBoolean(env, map, mapPut, "acceptsText", lease->acceptsText());
  sherpaonnx::PutString(env, map, mapPut, "modelType", sherpaonnx::TtsModelKindToString(lease->getModelKind()));
  return map;
}

// The generation options of a live pipeline start: the same resolve and model type policy as a
// call, without running one. Throws the coded failure.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeCheckGeneration(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject extra, jboolean live) {
  TtsLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return;
  sherpaonnx::TtsGenerationOptions resolved;
  ResolveGenerationOrThrow(env, *lease, options, extra, live, &resolved);
}

// Holds the reference audio of a live pipeline for its whole run: the input is checked in the
// order of every offline run (kind, existence, not empty) and its view is kept until
// nativeReleaseReference. Returns the hold id (0 after throwing the coded failure).
JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeHoldReference(
    JNIEnv* env, jclass /* clazz */, jstring bufferId) {
  auto view = std::make_shared<PaOfflineSampleView>();
  if (so_throw_coded(env, so_acquire_offline_input(so_offline_run::kTts, JStringToUtf8(env, bufferId), -1, -1,
                                                   view.get()))) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(g_referenceMutex);
  const jlong id = g_nextReference++;
  g_references[id] = std::move(view);
  return id;
}

// Ends a hold (an unknown or already released id is a no-op).
JNIEXPORT void JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeReleaseReference(
    JNIEnv* /* env */, jclass /* clazz */, jlong holdId) {
  std::lock_guard<std::mutex> lock(g_referenceMutex);
  g_references.erase(holdId);
}

// One generate call under one lease for the whole run: the options (sid, speed, silenceScale,
// numSteps, lang, referenceAudioBufferId, referenceText + the extra map) are resolved here by the
// shared parser; the text comes from `text` or the offline text buffer; a progress callback
// switches to the streaming run (progress, cancel). Returns the audio map (success=false with
// errorCode / error when the model gave none); throws the coded failure of an invalid option, the
// model type policy, the instance or a buffer.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeGenerate(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring text, jstring textBufferId,
    jobject options, jobject extra, jobjectArray phonemeCodepoints, jobjectArray tokens, jboolean live,
    jobject progressCallback, jlong referenceHold) {
  // A run with a progress callback (an operationId) registers before it leases the engine: a destroy
  // / re-init quiesce stops it and it ends as TTS_CANCELLED (template v2.5). A run without one has
  // no cancel hook and finishes on its lease.
  const sherpaonnx::so_run::RunGuard run(sherpaonnx::TtsRuns(), JStringToUtf8(env, instanceId));
  TtsLease lease = AcquireOrThrow(env, instanceId);
  if (!lease) return nullptr;

  sherpaonnx::TtsGenerationOptions generation;
  if (!ResolveGenerationOrThrow(env, *lease, options, extra, live, &generation)) return nullptr;
  generation.phonemeCodepoints = ParsePhonemes(env, phonemeCodepoints);
  generation.tokens = ParseTokens(env, tokens);

  ProgressBridge bridge;
  if (!ResolveProgressBridge(env, progressCallback, &bridge)) {
    sherpaonnx::JniThrowCoded(env, sherpaonnx::kTtsErrorGenerate, "Invalid TTS progress callback");
    return nullptr;
  }
  if (progressCallback != nullptr) bridge.run = &run;

  std::optional<sherpaonnx::VoiceCloneOptions> cloning =
      sherpaonnx::MakeTtsVoiceCloneOptions(generation, lease->config().silenceScale);
  // The reference audio: the hold of a live pipeline (kept for its whole run), else the buffer id
  // acquired for this call (a batch run).
  std::shared_ptr<PaOfflineSampleView> held;
  PaOfflineSampleView refView;
  const PaOfflineSampleView* reference = nullptr;
  if (generation.hasVoiceClone()) {
    if (referenceHold != 0) {
      std::lock_guard<std::mutex> lock(g_referenceMutex);
      const auto it = g_references.find(referenceHold);
      if (it != g_references.end()) held = it->second;
      if (!held) {
        sherpaonnx::JniThrowCoded(env, "TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND",
                                  "The reference audio of the pipeline was released");
        return nullptr;
      }
      reference = held.get();
    } else {
      // The reference audio is an input of the run (common/OfflineRunCodes.h): kind, existence, not empty.
      if (so_throw_coded(env, so_acquire_offline_input(so_offline_run::kTts, generation.referenceAudioBufferId, -1,
                                                       -1, &refView))) {
        return nullptr;
      }
      reference = &refView;
    }
    cloning->reference_pcm = reference->data;
    cloning->reference_pcm_count = static_cast<int32_t>(reference->count);
    cloning->reference_sample_rate = reference->sampleRate;
    cloning->reference_keepalive = reference->entry;
  }

  std::string textErr;
  const std::string resolved = ResolveTtsText(env, text, textBufferId, &textErr);
  if (!textErr.empty() && !JStringToUtf8(env, textBufferId).empty()) {
    // The text input buffer itself failed (as on iOS: TTS_BUFFER_NOT_FOUND).
    sherpaonnx::JniThrowCoded(env, "TTS_BUFFER_NOT_FOUND", textErr);
    return nullptr;
  }

  auto audio = progressCallback != nullptr
                   ? GenerateCollecting(*lease, resolved, generation.sid, generation.speed, cloning, &bridge)
                   : lease->generate(resolved, generation.sid, generation.speed, cloning);
  if (progressCallback != nullptr && run.IsStopped()) {
    // A stopped run may still hold the chunks made before it stopped: drop them.
    audio = sherpaonnx::TtsWrapper::AudioResult{};
    audio.errorCode = "TTS_CANCELLED";
    audio.errorMessage = "TTS synthesis was cancelled";
  }
  return AudioResultToMap(env, audio);
}

// Stops the batch generations of the instance that have an operationId (the quiesce step of a
// re-init or a destroy runs it through the `quiesce` Runnable); they end as TTS_CANCELLED.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeStopRuns(JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  sherpaonnx::TtsRuns().StopAll(JStringToUtf8(env, instanceId));
}

// Destroy (deferred free): the id is gone at once and `quiesce.run()` stops its live pipeline and its cancellable generations;
// the engine is released when the last use of it ends (at once when nobody uses it). It never
// waits and never answers busy: an unknown id is a no-op, a blank id throws TTS_INVALID_ARGUMENT.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, g_tts, sherpaonnx::kTtsCodes, "TTS", TTS_JNI_TAG, instanceId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_tts_nativeapi_TtsNative_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniStopRunsForShutdown(TTS_JNI_TAG, [] { sherpaonnx::TtsRuns().StopEverything(); });
  sherpaonnx::JniShutdownAll(TTS_JNI_TAG, g_tts);
}

}  // extern "C"
