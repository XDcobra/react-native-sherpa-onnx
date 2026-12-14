#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "jni/jni_utf8.h"
#include "jni/jni_native_guard.h"
#include "jni/jni_option_map.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-path-fill.h"

#include <android/log.h>
#include <jni.h>

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define ONLINE_STT_JNI_TAG "SherpaOnnx:online-stt"
#define LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, ONLINE_STT_JNI_TAG, __VA_ARGS__)
#define LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, ONLINE_STT_JNI_TAG, __VA_ARGS__)

namespace {

std::mutex g_online_stt_mutex;
std::unordered_map<std::string, std::shared_ptr<sherpaonnx::OnlineSttWrapper>>
    g_online_stt;

std::string CopyJstring(JNIEnv* env, jstring value) {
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

std::map<std::string, std::string> HashMapToStringMap(JNIEnv* env,
                                                      jobject map) {
  std::map<std::string, std::string> out;
  if (map == nullptr) return out;
  jclass mapClass = env->GetObjectClass(map);
  jmethodID entrySet =
      env->GetMethodID(mapClass, "entrySet", "()Ljava/util/Set;");
  jobject set = env->CallObjectMethod(map, entrySet);
  jclass setClass = env->GetObjectClass(set);
  jmethodID iterator =
      env->GetMethodID(setClass, "iterator", "()Ljava/util/Iterator;");
  jobject iter = env->CallObjectMethod(set, iterator);
  jclass iterClass = env->GetObjectClass(iter);
  jmethodID hasNext = env->GetMethodID(iterClass, "hasNext", "()Z");
  jmethodID next =
      env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;");
  jclass entryClass = env->FindClass("java/util/Map$Entry");
  jmethodID getKey =
      env->GetMethodID(entryClass, "getKey", "()Ljava/lang/Object;");
  jmethodID getValue =
      env->GetMethodID(entryClass, "getValue", "()Ljava/lang/Object;");
  while (env->CallBooleanMethod(iter, hasNext)) {
    jobject entry = env->CallObjectMethod(iter, next);
    auto keyObj = static_cast<jstring>(env->CallObjectMethod(entry, getKey));
    auto valObj =
        static_cast<jstring>(env->CallObjectMethod(entry, getValue));
    out[CopyJstring(env, keyObj)] = CopyJstring(env, valObj);
    env->DeleteLocalRef(entry);
  }
  return out;
}

std::shared_ptr<sherpaonnx::OnlineSttWrapper> Lookup(const std::string& id) {
  std::lock_guard<std::mutex> lock(g_online_stt_mutex);
  auto it = g_online_stt.find(id);
  if (it == g_online_stt.end()) return nullptr;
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

jobject InitResultMap(JNIEnv* env, const sherpaonnx::OnlineSttInitResult& result) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "success", result.success);
  sherpaonnx::PutString(env, map, mapPut, "executionProvider", result.executionProvider);
  sherpaonnx::PutString(env, map, mapPut, "providerReport", result.providerReport);
  sherpaonnx::PutString(env, map, mapPut, "error", result.error);
  if (!result.errorCode.empty()) {
    sherpaonnx::PutString(env, map, mapPut, "errorCode", result.errorCode);
  }
  return map;
}

}  // namespace

extern "C" {

// Init options cross as one typed map of only the keys the caller set (String / Double / Boolean);
// the defaults are applied once in C++ (sherpa-onnx-online-stt-init-defaults.h).
static jobject InitFailure(JNIEnv* env, const std::string& message) {
  sherpaonnx::OnlineSttInitResult result;
  result.error = message;
  return InitResultMap(env, result);
}

static bool ReadInitRequest(JNIEnv* env, jobject options, sherpaonnx::OnlineSttInitRequest* request,
                     std::string* error) {
  sherpaonnx::OptionMap map;
  if (!sherpaonnx::JavaMapToOptionMap(env, options, &map, error)) return false;
  return sherpaonnx::ParseOnlineSttInitRequest(map, request, error);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInitialize(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring modelDir,
    jobject options) {
  const std::string id = CopyJstring(env, instanceId);
  sherpaonnx::OnlineSttInitRequest request;
  std::string error;
  if (!ReadInitRequest(env, options, &request, &error)) {
    LOGE("nativeInitialize bad options id=%s: %s", id.c_str(), error.c_str());
    return InitFailure(env, error);
  }
  sherpaonnx::OnlineSttInitResult result;
  {
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    g_online_stt.erase(id);
    auto inst = std::make_shared<sherpaonnx::OnlineSttWrapper>();
    result = inst->initialize(CopyJstring(env, modelDir), request);
    if (result.success) {
      g_online_stt[id] = std::move(inst);
      LOGI("nativeInitialize ok id=%s", id.c_str());
    } else {
      LOGE("nativeInitialize failed id=%s: %s", id.c_str(),
           result.error.c_str());
    }
  }
  return InitResultMap(env, result);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInitializeCustom(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject pathsMap,
    jobject options) {
  const std::string id = CopyJstring(env, instanceId);
  sherpaonnx::OnlineSttInitRequest request;
  std::string error;
  if (!ReadInitRequest(env, options, &request, &error)) {
    LOGE("nativeInitializeCustom bad options id=%s: %s", id.c_str(), error.c_str());
    return InitFailure(env, error);
  }
  sherpaonnx::OnlineSttModelPaths paths;
  sherpaonnx::FillOnlineSttModelPathsFromStringMap(
      HashMapToStringMap(env, pathsMap), paths);

  sherpaonnx::OnlineSttInitResult result;
  {
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    g_online_stt.erase(id);
    auto inst = std::make_shared<sherpaonnx::OnlineSttWrapper>();
    result = inst->initializeCustom(paths, request);
    if (result.success) {
      g_online_stt[id] = std::move(inst);
      LOGI("nativeInitializeCustom ok id=%s", id.c_str());
    } else {
      LOGE("nativeInitializeCustom failed id=%s: %s", id.c_str(),
           result.error.c_str());
    }
  }
  return InitResultMap(env, result);
}

// The samples one pipeline worker drains per step (StreamingChunkSize.h): the raw request
// (0 = unset) in, the chunk size out, -1 when the request is rejected.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeResolveChunkSize(
    JNIEnv* /* env */, jclass /* clazz */, jdouble requested, jint sampleRate) {
  int32_t chunkSize = 0;
  if (!sherpaonnx::ResolveOnlineSttChunkSize(requested, sampleRate, &chunkSize)) return -1;
  return chunkSize;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeChunkSizeMessage(
    JNIEnv* env, jclass /* clazz */, jint sampleRate) {
  return sherpaonnx::NewJStringUtf8(env, sherpaonnx::StreamingChunkSizeMessage(sampleRate));
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeCreateStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jstring hotwords) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return JNI_FALSE;
  const std::string sid = CopyJstring(env, streamId);
  const std::string hw = CopyJstring(env, hotwords);
  bool ok = false;
  sherpaonnx::SttNativeFailure failure;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer CreateStream", [&] {
        ok = inst->createStream(sid, hw, &failure);
      })) {
    return JNI_FALSE;
  }
  // A std::bad_alloc is not a plain "stream exists / not ready" false: raise it.
  if (!ok && failure.code == sherpaonnx::kSttErrorOutOfMemory) {
    sherpaonnx::JniThrowOutOfMemory(env, failure.message);
    return JNI_FALSE;
  }
  return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeAcceptWaveform(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId,
    jint sampleRate, jfloatArray samples) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return;
  const auto pcm = CopyFloatArray(env, samples);
  if (!pcm.empty()) {
    const std::string sid = CopyJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineStream AcceptWaveform", [&] {
      inst->acceptWaveform(sid, sampleRate, pcm.data(), pcm.size());
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeInputFinished(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (inst) {
    const std::string sid = CopyJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineStream InputFinished", [&] {
      inst->inputFinished(sid);
    });
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeIsReady(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return JNI_FALSE;
  const std::string sid = CopyJstring(env, streamId);
  bool ready = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer IsReady", [&] {
        ready = inst->isReady(sid);
      })) {
    return JNI_FALSE;
  }
  return ready ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeDecode(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (inst) {
    const std::string sid = CopyJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer Decode", [&] {
      inst->decode(sid);
    });
  }
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeGetResult(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  sherpaonnx::OnlineSttStreamResult result;
  if (inst) {
    const std::string sid = CopyJstring(env, streamId);
    if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer GetResult", [&] {
          result = inst->getResult(sid);
        })) {
      return nullptr;
    }
  }

  sherpaonnx::PutString(env, map, mapPut, "text", result.text);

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

  if (result.startTimeUs >= 0) {
    jclass longClass = env->FindClass("java/lang/Long");
    if (longClass) {
      jmethodID box = env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;");
      jobject boxed = env->CallStaticObjectMethod(longClass, box,
                                                  static_cast<jlong>(result.startTimeUs));
      jstring key = env->NewStringUTF("startTimeUs");
      env->CallObjectMethod(map, mapPut, key, boxed);
      env->DeleteLocalRef(key);
      env->DeleteLocalRef(boxed);
      env->DeleteLocalRef(longClass);
    }
  }

  return map;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeIsEndpoint(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return JNI_FALSE;
  const std::string sid = CopyJstring(env, streamId);
  bool endpoint = false;
  if (!sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer IsEndpoint", [&] {
        endpoint = inst->isEndpoint(sid);
      })) {
    return JNI_FALSE;
  }
  return endpoint ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeResetStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (inst) {
    const std::string sid = CopyJstring(env, streamId);
    sherpaonnx::JniGuardNativeRun(env, "OnlineRecognizer Reset", [&] {
      inst->resetStream(sid);
    });
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeReleaseStream(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring streamId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (inst) inst->releaseStream(CopyJstring(env, streamId));
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeGetSampleRate(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return 16000;
  return inst->getSampleRate();
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeGetTailPadSamples(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  auto inst = Lookup(CopyJstring(env, instanceId));
  if (!inst) return 0;
  return static_cast<jint>(inst->tailPadSamples());
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeHasInstance(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  std::lock_guard<std::mutex> lock(g_online_stt_mutex);
  return g_online_stt.count(CopyJstring(env, instanceId)) > 0 ? JNI_TRUE
                                                              : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeUnload(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  const std::string id = CopyJstring(env, instanceId);
  std::shared_ptr<sherpaonnx::OnlineSttWrapper> removed;
  {
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    auto it = g_online_stt.find(id);
    if (it != g_online_stt.end()) {
      removed = std::move(it->second);
      g_online_stt.erase(it);
    }
  }
  if (removed) {
    removed->unload();
    LOGI("nativeUnload id=%s", id.c_str());
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_stt_facade_SherpaOnnxOnlineSttHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  std::unordered_map<std::string, std::shared_ptr<sherpaonnx::OnlineSttWrapper>>
      local;
  {
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    local.swap(g_online_stt);
  }
  for (auto& entry : local) {
    if (entry.second) entry.second->unload();
  }
  LOGI("nativeShutdownAll cleared=%zu", local.size());
}

}  // extern "C"
