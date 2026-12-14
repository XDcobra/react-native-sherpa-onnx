/**
 * jni_option_map.h
 *
 * Converts a java.util.Map<String, Object> (values String / Double / Boolean, and the other
 * boxed numbers) to the typed OptionMap of common/OptionMap.h. No value is printed to text on
 * the way, so a number keeps its exact binary value. A null value is skipped (unset); any other
 * value type fails the conversion with a message naming the key.
 */

#ifndef SHERPA_ONNX_JNI_OPTION_MAP_H
#define SHERPA_ONNX_JNI_OPTION_MAP_H

#include "OptionMap.h"

#include <jni.h>

#include <string>

namespace sherpaonnx {

namespace jni_option_map_detail {

inline std::string Utf8(JNIEnv* env, jstring value) {
  if (value == nullptr) return {};
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (chars == nullptr) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

}  // namespace jni_option_map_detail

/**
 * `map` may be null (empty result, true). Returns false with `error` set when a value has an
 * unsupported type or a JNI call failed.
 */
inline bool JavaMapToOptionMap(JNIEnv* env, jobject map, OptionMap* out, std::string* error) {
  if (map == nullptr) return true;
  jclass mapClass = env->GetObjectClass(map);
  jmethodID entrySet = env->GetMethodID(mapClass, "entrySet", "()Ljava/util/Set;");
  jobject set = entrySet ? env->CallObjectMethod(map, entrySet) : nullptr;
  jclass setClass = set ? env->GetObjectClass(set) : nullptr;
  jmethodID iteratorId = setClass ? env->GetMethodID(setClass, "iterator", "()Ljava/util/Iterator;") : nullptr;
  jobject iter = iteratorId ? env->CallObjectMethod(set, iteratorId) : nullptr;
  jclass iterClass = iter ? env->GetObjectClass(iter) : nullptr;
  jmethodID hasNext = iterClass ? env->GetMethodID(iterClass, "hasNext", "()Z") : nullptr;
  jmethodID next = iterClass ? env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;") : nullptr;
  jclass entryClass = env->FindClass("java/util/Map$Entry");
  jmethodID getKey = entryClass ? env->GetMethodID(entryClass, "getKey", "()Ljava/lang/Object;") : nullptr;
  jmethodID getValue = entryClass ? env->GetMethodID(entryClass, "getValue", "()Ljava/lang/Object;") : nullptr;
  jclass stringClass = env->FindClass("java/lang/String");
  jclass numberClass = env->FindClass("java/lang/Number");
  jclass booleanClass = env->FindClass("java/lang/Boolean");
  jmethodID doubleValue = numberClass ? env->GetMethodID(numberClass, "doubleValue", "()D") : nullptr;
  jmethodID booleanValue = booleanClass ? env->GetMethodID(booleanClass, "booleanValue", "()Z") : nullptr;

  bool ok = hasNext && next && getKey && getValue && stringClass && doubleValue && booleanValue;
  if (!ok) {
    if (error) *error = "option map: JNI lookup failed";
  }
  while (ok && env->CallBooleanMethod(iter, hasNext)) {
    jobject entry = env->CallObjectMethod(iter, next);
    jobject keyObj = env->CallObjectMethod(entry, getKey);
    jobject valObj = env->CallObjectMethod(entry, getValue);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      if (error) *error = "option map: reading an entry failed";
      ok = false;
    } else if (keyObj == nullptr || !env->IsInstanceOf(keyObj, stringClass)) {
      if (error) *error = "option map: a key is not a string";
      ok = false;
    } else if (valObj != nullptr) {
      const std::string key = jni_option_map_detail::Utf8(env, static_cast<jstring>(keyObj));
      if (env->IsInstanceOf(valObj, stringClass)) {
        (*out)[key] = OptionValue::String(jni_option_map_detail::Utf8(env, static_cast<jstring>(valObj)));
      } else if (env->IsInstanceOf(valObj, booleanClass)) {
        (*out)[key] = OptionValue::Bool(env->CallBooleanMethod(valObj, booleanValue) == JNI_TRUE);
      } else if (env->IsInstanceOf(valObj, numberClass)) {
        (*out)[key] = OptionValue::Number(env->CallDoubleMethod(valObj, doubleValue));
      } else {
        if (error) *error = "option '" + key + "' has an unsupported value type";
        ok = false;
      }
    }
    if (entry) env->DeleteLocalRef(entry);
    if (keyObj) env->DeleteLocalRef(keyObj);
    if (valObj) env->DeleteLocalRef(valObj);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  for (jobject ref : {static_cast<jobject>(mapClass), set, static_cast<jobject>(setClass), iter,
                      static_cast<jobject>(iterClass), static_cast<jobject>(entryClass),
                      static_cast<jobject>(stringClass), static_cast<jobject>(numberClass),
                      static_cast<jobject>(booleanClass)}) {
    if (ref) env->DeleteLocalRef(ref);
  }
  return ok;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_JNI_OPTION_MAP_H
