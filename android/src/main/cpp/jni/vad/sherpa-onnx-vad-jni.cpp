#include "sherpa-onnx-vad-engine-wrapper.h"
#include "sherpa-onnx-vad-init.h"
#include "init/SoReinit.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "jni/offline_pcm_view.h"
#include "jni/jni_native_guard.h"

#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "jni/jni_common.h"
#include "jni/jni_option_map.h"
#include "jni/jni_utf8.h"

using sherpaonnx::NewHashMap;
using sherpaonnx::CopyFloatArray;

#define VAD_JNI_TAG "SherpaOnnx:vad"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, VAD_JNI_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, VAD_JNI_TAG, __VA_ARGS__)

namespace {

// Instance id -> engine; an id whose (re-)init failed stays registered with no engine.
sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> g_vad;

jobject NewArrayList(JNIEnv* env, jmethodID* outAdd) {
  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID init = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID add =
      env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  if (!init || !add) {
    env->DeleteLocalRef(listClass);
    return nullptr;
  }
  jobject list = env->NewObject(listClass, init);
  env->DeleteLocalRef(listClass);
  if (!list) return nullptr;
  *outAdd = add;
  return list;
}

bool PutInt(JNIEnv* env, jobject map, jmethodID putId, const char* key,
            jint value) {
  jclass intClass = env->FindClass("java/lang/Integer");
  if (!intClass) return false;
  jmethodID valueOf =
      env->GetStaticMethodID(intClass, "valueOf", "(I)Ljava/lang/Integer;");
  if (!valueOf) {
    env->DeleteLocalRef(intClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(intClass, valueOf, value);
  env->DeleteLocalRef(intClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

bool PutLong(JNIEnv* env, jobject map, jmethodID putId, const char* key,
             jlong value) {
  jclass longClass = env->FindClass("java/lang/Long");
  if (!longClass) return false;
  jmethodID valueOf =
      env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;");
  if (!valueOf) {
    env->DeleteLocalRef(longClass);
    return false;
  }
  jobject boxed = env->CallStaticObjectMethod(longClass, valueOf, value);
  env->DeleteLocalRef(longClass);
  if (!boxed) return false;
  jstring jkey = env->NewStringUTF(key);
  env->CallObjectMethod(map, putId, jkey, boxed);
  env->DeleteLocalRef(jkey);
  env->DeleteLocalRef(boxed);
  return true;
}

std::shared_ptr<sherpaonnx::VadEngineWrapper> Lookup(const std::string& id) {
  return g_vad.get(id);
}

}  // namespace

extern "C" {

// One call for the whole init (detect, validate, defaults, load): `options` holds initMode /
// modelDir / modelType / quantization and the VAD scalars exactly as the caller sent them,
// `modelPaths` the custom path map (see sherpa-onnx-vad-init.h). Re-init releases the old engine
// first; a failure leaves the id registered but uninitialized (common/init/SoReinit.h).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options,
    jobject modelPaths) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);

  sherpaonnx::VadEngineInitializeResult result;
  sherpaonnx::VadEngineConfig config;
  std::shared_ptr<sherpaonnx::VadEngineWrapper> loaded;
  const sherpaonnx::SoReinitResult state = g_vad.reinit(
      id,
      [&](sherpaonnx::VadEngineWrapper& engine) {
        sherpaonnx::OptionMap optionMap;
        sherpaonnx::OptionMap pathMap;
        sherpaonnx::VadInitResolved resolved;
        std::string error;
        if (!sherpaonnx::JavaMapToOptionMap(env, options, &optionMap, &error) ||
            !sherpaonnx::JavaMapToOptionMap(env, modelPaths, &pathMap, &error) ||
            !sherpaonnx::ResolveVadInit(optionMap, pathMap, &resolved, &error)) {
          result.error = error;
          return false;
        }
        config = resolved.config;
        result = engine.initialize(config);
        return result.success;
      },
      &loaded);
  if (state == sherpaonnx::SoReinitResult::kDestroyed) {
    result.success = false;
    result.error = "VAD instance was destroyed during init";
  }
  if (!result.success) {
    LOGE("nativeInitialize failed id=%s: %s", id.c_str(), result.error.c_str());
  } else {
    LOGI("nativeInitialize ok id=%s type=%s", id.c_str(), config.modelType.c_str());
  }

  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", result.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", result.providerReport);
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  if (result.success && loaded) {
    // What the engine runs with, for the pipeline of the Kotlin side (it keeps no default).
    sherpaonnx::PutString(env, map, mapPut, "modelType", config.modelType);
    PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(loaded->sampleRate()));
    PutInt(env, map, mapPut, "windowSize", static_cast<jint>(loaded->windowSize()));
  }
  if (result.outOfMemory) {
    sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
  }
  return map;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  auto inst = Lookup(id);
  if (!inst) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", [&] {
      inst->acceptWaveform(pcm.data(), static_cast<int32_t>(pcm.size()));
    });
  }
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeAcceptOfflineBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jint windowSize) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  auto inst = Lookup(id);
  if (!inst) {
    sherpaonnx::JniThrowCoded(env, "VAD_INVALID_ARGUMENT", "VAD instance not initialized: " + id);
    return -1;
  }

  PaOfflineSampleView view;
  // The coded failure of the buffer itself (missing, file changed, bad range).
  if (!JniAcquireOfflineInputOrThrow(env, so_offline_run::kVad, bufferId, -1, -1, &view)) {
    return -1;
  }

  const int32_t frame = windowSize > 0 ? static_cast<int32_t>(windowSize) : 1;
  const int32_t n = static_cast<int32_t>(
      std::min(view.count, static_cast<size_t>(std::numeric_limits<int32_t>::max())));
  const float* data = view.data;
  int32_t idx = 0;
  jint chunks = 0;
  const bool fed = sherpaonnx::JniGuardNativeRun(
      env, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", [&] {
        while (idx < n) {
          const int32_t end = std::min(idx + frame, n);
          const int32_t count = end - idx;
          // The last window may be partial: the detector keeps the leftover samples. Flush adds
          // them to an open segment; without one the engine wrapper's flush scores them in a
          // zero-padded window, so speech starting there is kept.
          if (data != nullptr) inst->acceptWaveform(data + idx, count);
          chunks += 1;
          idx = end;
        }
      });
  return fed ? chunks : -1;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeFlush(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(sherpaonnx::JStringToUtf8(env, instanceId));
  if (inst) {
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorFlush", [&] {
      inst->flush();
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeReset(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(sherpaonnx::JStringToUtf8(env, instanceId));
  if (inst) {
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorReset", [&] {
      inst->reset();
    });
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeIsSpeechDetected(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(sherpaonnx::JStringToUtf8(env, instanceId));
  if (!inst) return JNI_FALSE;
  return inst->isSpeechDetected() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativePopSegments(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(sherpaonnx::JStringToUtf8(env, instanceId));
  jmethodID listAdd = nullptr;
  jobject list = NewArrayList(env, &listAdd);
  if (!list) return nullptr;
  if (!inst) return list;

  std::vector<sherpaonnx::VadEngineSegment> segments;
  if (!sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxVoiceActivityDetectorFront", [&] {
        segments = inst->popSegments();
      })) {
    return list;
  }
  for (const auto& seg : segments) {
    jmethodID mapPut = nullptr;
    jobject map = NewHashMap(env, &mapPut);
    if (!map) continue;
    PutLong(env, map, mapPut, "startSample", static_cast<jlong>(seg.startSample));
    PutLong(env, map, mapPut, "endSample", static_cast<jlong>(seg.endSample));
    PutLong(env, map, mapPut, "durationUs", static_cast<jlong>(seg.durationUs));
    env->CallBooleanMethod(list, listAdd, map);
    env->DeleteLocalRef(map);
  }
  return list;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeHasInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  return Lookup(sherpaonnx::JStringToUtf8(env, instanceId)) != nullptr ? JNI_TRUE
                                                                 : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  const std::string id = sherpaonnx::JStringToUtf8(env, instanceId);
  // Drops the id too, so a destroy also clears an id whose re-init failed.
  std::shared_ptr<sherpaonnx::VadEngineWrapper> removed = g_vad.remove(id);
  if (removed) {
    removed->release();
    LOGI("nativeUnload id=%s", id.c_str());
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_vad_facade_SherpaOnnxVadHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  auto all = g_vad.removeAll();
  for (auto& kv : all) {
    if (kv.second) kv.second->release();
  }
  LOGI("nativeShutdownAll count=%zu", all.size());
}

}  // extern "C"
