#pragma once

#include <jni.h>
#include <cstdint>
#include <string>
#include <vector>

namespace sherpaonnx {

// Fields of the remaining hand-built maps. Literal ASCII keys only.
// A failed write returns false and preserves any Java exception.
[[nodiscard]] bool PutBoolean(JNIEnv* env, jobject map, jmethodID put, const char* key, bool value);
[[nodiscard]] bool PutInt(JNIEnv* env, jobject map, jmethodID put, const char* key, jint value);
[[nodiscard]] bool PutLong(JNIEnv* env, jobject map, jmethodID put, const char* key, jlong value);
[[nodiscard]] bool PutDouble(JNIEnv* env, jobject map, jmethodID put, const char* key, jdouble value);
[[nodiscard]] bool PutString(JNIEnv* env, jobject map, jmethodID put, const char* key, const std::string& value,
                             bool keepEmpty = false);
[[nodiscard]] bool PutStringList(JNIEnv* env, jobject map, jmethodID put, const char* key,
                                 const std::vector<std::string>& strings);
[[nodiscard]] bool PutLongArray(JNIEnv* env, jobject map, jmethodID put, const char* key,
                                const std::vector<int64_t>& values);
[[nodiscard]] bool PutFloatArray(JNIEnv* env, jobject map, jmethodID put, const char* key,
                                 const std::vector<float>& values);
// Consumes the local reference even when a Java call fails.
[[nodiscard]] bool PutLocal(JNIEnv* env, jobject map, jmethodID put, const char* key, jobject value);

// Callers short-circuit the writes with && and give up ownership of the map here.
[[nodiscard]] inline jobject FinishMap(JNIEnv* env, jobject map, bool complete) {
  if (complete) return map;
  env->DeleteLocalRef(map);
  return nullptr;
}

}  // namespace sherpaonnx
