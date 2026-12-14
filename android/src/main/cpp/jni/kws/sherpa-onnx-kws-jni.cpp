#include "sherpa-onnx-kws-init-defaults.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "jni/jni_utf8.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "sherpa-onnx-detect-jni-common.h"

#include <android/log.h>
#include <jni.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define KWS_JNI_TAG "SherpaOnnx:kws"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, KWS_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, KWS_JNI_TAG, __VA_ARGS__)

namespace {

std::mutex g_kws_mutex;
std::unordered_map<std::string, std::shared_ptr<sherpaonnx::KwsEngineWrapper>>
    g_kws;

std::string CopyRequiredJstring(JNIEnv* env, jstring value) {
  if (value == nullptr) return {};
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (chars == nullptr) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

jobject NewHashMap(JNIEnv* env, jmethodID* outPut) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) return nullptr;
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(
      mapClass, "put",
      "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jobject map = env->NewObject(mapClass, mapInit);
  env->DeleteLocalRef(mapClass);
  if (!map) return nullptr;
  *outPut = mapPut;
  return map;
}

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

// The init result handed to Kotlin; the spotter's input rate is set on success only.
jobject KwsInitResultMap(JNIEnv* env, const sherpaonnx::KwsEngineInitResult& result,
                         int32_t sampleRate) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", result.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", result.providerReport);
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  // The spotter's input rate: a pipeline start checks its live audio input against it.
  if (result.success) PutLong(env, map, mapPut, "sampleRate", sampleRate);
  if (result.outOfMemory) {
    sherpaonnx::PutBoolean(env, map, mapPut, sherpaonnx::kJniOutOfMemoryKey, true);
  }
  return map;
}

std::shared_ptr<sherpaonnx::KwsEngineWrapper> Lookup(const std::string& id) {
  std::lock_guard<std::mutex> lock(g_kws_mutex);
  auto it = g_kws.find(id);
  if (it == g_kws.end()) return nullptr;
  return it->second;
}

std::vector<float> CopyFloatArray(JNIEnv* env, jfloatArray arr) {
  std::vector<float> out;
  if (arr == nullptr) return out;
  const jsize n = env->GetArrayLength(arr);
  if (n <= 0) return out;
  out.resize(static_cast<size_t>(n));
  env->GetFloatArrayRegion(arr, 0, n, out.data());
  return out;
}

}  // namespace

extern "C" {

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring encoder,
    jstring decoder, jstring joiner, jstring tokens, jstring keywordsFile,
    jobject options) {
  const std::string id = CopyRequiredJstring(env, instanceId);
  const std::string enc = CopyRequiredJstring(env, encoder);
  const std::string dec = CopyRequiredJstring(env, decoder);
  const std::string joi = CopyRequiredJstring(env, joiner);
  const std::string tok = CopyRequiredJstring(env, tokens);
  const std::string kw = CopyRequiredJstring(env, keywordsFile);

  // Only the keys the caller set cross (String / Double / Boolean); the defaults are applied in
  // C++ (sherpa-onnx-kws-init-defaults.h).
  sherpaonnx::KwsInitRequest request;
  {
    sherpaonnx::OptionMap map;
    std::string error;
    if (!sherpaonnx::JavaMapToOptionMap(env, options, &map, &error) ||
        !sherpaonnx::ParseKwsInitRequest(map, &request, &error)) {
      LOGE("nativeInitialize bad options id=%s: %s", id.c_str(), error.c_str());
      sherpaonnx::KwsEngineInitResult bad;
      bad.error = error;
      return KwsInitResultMap(env, bad, 0);
    }
  }

  sherpaonnx::KwsEngineInitResult result;
  int32_t sampleRate = 0;
  {
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    g_kws.erase(id);
    auto inst = std::make_shared<sherpaonnx::KwsEngineWrapper>();
    result = inst->initialize(enc, dec, joi, tok, kw, request);
    if (!result.success) {
      LOGE("nativeInitialize failed id=%s: %s", id.c_str(),
           result.error.c_str());
    } else {
      sampleRate = inst->getSampleRate();
      g_kws[id] = std::move(inst);
      LOGI("nativeInitialize ok id=%s", id.c_str());
    }
  }

  return KwsInitResultMap(env, result, sampleRate);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeCreateStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jstring keywords) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (!inst) return JNI_FALSE;
  bool ok = false;
  const std::string sid = CopyRequiredJstring(env, streamId);
  const std::string kw = CopyRequiredJstring(env, keywords);
  if (!sherpaonnx::JniGuardNativeRun(env, "KWS createStream", [&] {
        ok = inst->createStream(sid, kw);
      })) {
    return JNI_FALSE;
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jint sampleRate, jfloatArray samples) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (!inst) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    const std::string sid = CopyRequiredJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "KWS acceptWaveform", [&] {
      inst->acceptWaveform(sid, sampleRate, pcm.data(), pcm.size());
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeInputFinished(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (inst) {
    const std::string sid = CopyRequiredJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "KWS inputFinished", [&] {
      inst->inputFinished(sid);
    });
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeIsReady(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (!inst) return JNI_FALSE;
  const std::string sid = CopyRequiredJstring(env, streamId);
  bool ready = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "KWS isReady", [&] {
        ready = inst->isReady(sid);
      })) {
    return JNI_FALSE;
  }
  return ready ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeDecode(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (inst) {
    const std::string sid = CopyRequiredJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxDecodeKeywordStream", [&] {
      inst->decode(sid);
    });
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeGetResult(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  sherpaonnx::KwsEngineStreamResult result;
  if (inst) {
    const std::string sid = CopyRequiredJstring(env, streamId);
    if (!sherpaonnx::JniGuardNativeRun(env, "SherpaOnnxGetKeywordResult", [&] {
          result = inst->getResult(sid);
        })) {
      return nullptr;
    }
  }

  sherpaonnx::PutString(env, map, mapPut, "keyword", result.keyword);
  PutLong(env, map, mapPut, "startUs", static_cast<jlong>(result.startUs));

  jmethodID listAdd = nullptr;
  jobject tokens = NewArrayList(env, &listAdd);
  if (tokens && listAdd) {
    for (const auto& t : result.tokens) {
      jstring js = sherpaonnx::NewJStringUtf8(env, t);
      env->CallBooleanMethod(tokens, listAdd, js);
      env->DeleteLocalRef(js);
    }
    jstring key = env->NewStringUTF("tokens");
    env->CallObjectMethod(map, mapPut, key, tokens);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(tokens);
  }

  jlongArray ts = env->NewLongArray(static_cast<jsize>(result.timestampsUs.size()));
    if (ts) {
      if (!result.timestampsUs.empty()) {
        env->SetLongArrayRegion(ts, 0, static_cast<jsize>(result.timestampsUs.size()),
                                reinterpret_cast<const jlong*>(result.timestampsUs.data()));
      }
      jstring key = env->NewStringUTF("timestampsUs");
    env->CallObjectMethod(map, mapPut, key, ts);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(ts);
  }

  return map;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeResetStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (inst) {
    inst->resetStream(CopyRequiredJstring(env, streamId));
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeReleaseStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyRequiredJstring(env, instanceId));
  if (inst) {
    inst->releaseStream(CopyRequiredJstring(env, streamId));
  }
}

// The samples one pipeline worker drains per step (StreamingChunkSize.h): the raw request
// (0 = unset) in, the chunk size out, -1 when the request is rejected.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeResolveChunkSize(
    JNIEnv* /* env */, jclass /* clazz */, jdouble requested, jint sampleRate) {
  int32_t chunkSize = 0;
  if (!sherpaonnx::ResolveKwsChunkSize(requested, sampleRate, &chunkSize)) return -1;
  return chunkSize;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeChunkSizeMessage(
    JNIEnv* env, jclass /* clazz */, jint sampleRate) {
  return sherpaonnx::NewJStringUtf8(env, sherpaonnx::StreamingChunkSizeMessage(sampleRate));
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeHasInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  std::lock_guard<std::mutex> lock(g_kws_mutex);
  return g_kws.count(CopyRequiredJstring(env, instanceId)) > 0 ? JNI_TRUE
                                                               : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  const std::string id = CopyRequiredJstring(env, instanceId);
  std::shared_ptr<sherpaonnx::KwsEngineWrapper> removed;
  {
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    auto it = g_kws.find(id);
    if (it != g_kws.end()) {
      removed = std::move(it->second);
      g_kws.erase(it);
    }
  }
  if (removed) {
    removed->unload();
    LOGI("nativeUnload id=%s", id.c_str());
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_kws_facade_SherpaOnnxKwsHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  std::unordered_map<std::string, std::shared_ptr<sherpaonnx::KwsEngineWrapper>>
      local;
  {
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    local.swap(g_kws);
  }
  for (auto& entry : local) {
    if (entry.second) entry.second->unload();
  }
  LOGI("nativeShutdownAll cleared=%zu", local.size());
}

}  // extern "C"
