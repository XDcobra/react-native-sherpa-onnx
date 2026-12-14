/**
 * jni_common.h
 *
 * The small JNI helpers every engine binding used to carry its own copy of: Java HashMap<String,
 * String> -> std::map, a new java.util.HashMap, a Java float[] -> std::vector. All strings go
 * through JStringToUtf8 (standard UTF-8, never JNI's modified UTF-8). The typed option reader is
 * jni_option_map.h.
 */
#pragma once

#include <jni.h>

#include <map>
#include <string>
#include <vector>

#include "jni/jni_utf8.h"

namespace sherpaonnx {

/**
 * Java Map<String,String> -> std::map. Null keys, null values and empty values are skipped (an empty
 * path is the same as an unset one for every model-paths filler).
 */
inline std::map<std::string, std::string> JavaHashMapToStringMap(JNIEnv* env, jobject map) {
  std::map<std::string, std::string> out;
  if (!map) return out;

  jclass mapClass = env->FindClass("java/util/Map");
  jclass entryClass = env->FindClass("java/util/Map$Entry");
  jclass setClass = env->FindClass("java/util/Set");
  jclass iteratorClass = env->FindClass("java/util/Iterator");
  auto release = [&]() {
    if (mapClass) env->DeleteLocalRef(mapClass);
    if (entryClass) env->DeleteLocalRef(entryClass);
    if (setClass) env->DeleteLocalRef(setClass);
    if (iteratorClass) env->DeleteLocalRef(iteratorClass);
  };
  if (!mapClass || !entryClass || !setClass || !iteratorClass) {
    release();
    return out;
  }

  jmethodID entrySet = env->GetMethodID(mapClass, "entrySet", "()Ljava/util/Set;");
  jmethodID setIterator = env->GetMethodID(setClass, "iterator", "()Ljava/util/Iterator;");
  jmethodID iteratorHasNext = env->GetMethodID(iteratorClass, "hasNext", "()Z");
  jmethodID iteratorNext = env->GetMethodID(iteratorClass, "next", "()Ljava/lang/Object;");
  jmethodID entryGetKey = env->GetMethodID(entryClass, "getKey", "()Ljava/lang/Object;");
  jmethodID entryGetValue = env->GetMethodID(entryClass, "getValue", "()Ljava/lang/Object;");
  if (!entrySet || !setIterator || !iteratorHasNext || !iteratorNext || !entryGetKey ||
      !entryGetValue) {
    release();
    return out;
  }

  jobject entries = env->CallObjectMethod(map, entrySet);
  if (!entries) {
    release();
    return out;
  }
  jobject it = env->CallObjectMethod(entries, setIterator);
  env->DeleteLocalRef(entries);
  if (!it) {
    release();
    return out;
  }

  while (env->CallBooleanMethod(it, iteratorHasNext)) {
    jobject entry = env->CallObjectMethod(it, iteratorNext);
    if (!entry) continue;
    jstring jkey = static_cast<jstring>(env->CallObjectMethod(entry, entryGetKey));
    jstring jval = static_cast<jstring>(env->CallObjectMethod(entry, entryGetValue));
    if (jkey && jval) {
      std::string value = JStringToUtf8(env, jval);
      if (!value.empty()) out[JStringToUtf8(env, jkey)] = std::move(value);
    }
    if (jkey) env->DeleteLocalRef(jkey);
    if (jval) env->DeleteLocalRef(jval);
    env->DeleteLocalRef(entry);
  }

  env->DeleteLocalRef(it);
  release();
  return out;
}

/** A new java.util.HashMap; outPut receives its `put` method id. Null on failure. */
inline jobject NewHashMap(JNIEnv* env, jmethodID* outPut) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) return nullptr;
  jmethodID init = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID put = env->GetMethodID(mapClass, "put",
                                   "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!init || !put) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jobject map = env->NewObject(mapClass, init);
  env->DeleteLocalRef(mapClass);
  if (!map) return nullptr;
  if (outPut) *outPut = put;
  return map;
}

/** Java float[] -> std::vector (null or empty gives an empty vector). */
inline std::vector<float> CopyFloatArray(JNIEnv* env, jfloatArray arr) {
  std::vector<float> out;
  if (arr == nullptr) return out;
  const jsize n = env->GetArrayLength(arr);
  if (n <= 0) return out;
  out.resize(static_cast<size_t>(n));
  env->GetFloatArrayRegion(arr, 0, n, out.data());
  return out;
}

}  // namespace sherpaonnx
