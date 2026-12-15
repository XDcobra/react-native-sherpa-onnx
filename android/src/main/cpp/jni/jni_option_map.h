/**
 * jni_option_map.h
 *
 * Converts a java.util.Map<String, Object> (values String / Double / Boolean, and the other
 * boxed numbers) to the typed OptionMap of common/OptionMap.h. No value is printed to text on
 * the way, so a number keeps its exact binary value; strings are read as standard UTF-8. A null
 * value is skipped (unset); any other value type (an array, a map, ...) becomes an "unsupported"
 * entry that the shared parsers reject, exactly like the iOS converter. A JNI call that leaves a
 * pending Java exception fails the conversion (the exception is cleared).
 */

#ifndef SHERPA_ONNX_JNI_OPTION_MAP_H
#define SHERPA_ONNX_JNI_OPTION_MAP_H

#include "OptionMap.h"
#include "jni/jni_utf8.h"

#include <jni.h>

#include <string>

namespace sherpaonnx {

/**
 * `map` may be null (empty result, true). Returns false with `error` set when a JNI call failed.
 */
inline bool JavaMapToOptionMap(JNIEnv* env, jobject map, OptionMap* out, std::string* error) {
  if (map == nullptr) return true;
  auto fail = [&](const char* message) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (error) *error = message;
    return false;
  };
  jclass mapClass = env->GetObjectClass(map);
  jmethodID entrySet = mapClass ? env->GetMethodID(mapClass, "entrySet", "()Ljava/util/Set;") : nullptr;
  jobject set = entrySet ? env->CallObjectMethod(map, entrySet) : nullptr;
  jclass setClass = set && !env->ExceptionCheck() ? env->GetObjectClass(set) : nullptr;
  jmethodID iteratorId = setClass ? env->GetMethodID(setClass, "iterator", "()Ljava/util/Iterator;") : nullptr;
  jobject iter = iteratorId ? env->CallObjectMethod(set, iteratorId) : nullptr;
  jclass iterClass = iter && !env->ExceptionCheck() ? env->GetObjectClass(iter) : nullptr;
  jmethodID hasNext = iterClass ? env->GetMethodID(iterClass, "hasNext", "()Z") : nullptr;
  jmethodID next = hasNext ? env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;") : nullptr;
  jclass entryClass = next ? env->FindClass("java/util/Map$Entry") : nullptr;
  jmethodID getKey = entryClass ? env->GetMethodID(entryClass, "getKey", "()Ljava/lang/Object;") : nullptr;
  jmethodID getValue = getKey ? env->GetMethodID(entryClass, "getValue", "()Ljava/lang/Object;") : nullptr;
  jclass stringClass = getValue ? env->FindClass("java/lang/String") : nullptr;
  jclass numberClass = stringClass ? env->FindClass("java/lang/Number") : nullptr;
  jclass booleanClass = numberClass ? env->FindClass("java/lang/Boolean") : nullptr;
  jmethodID doubleValue = booleanClass ? env->GetMethodID(numberClass, "doubleValue", "()D") : nullptr;
  jmethodID booleanValue = doubleValue ? env->GetMethodID(booleanClass, "booleanValue", "()Z") : nullptr;

  bool ok = true;
  if (!(hasNext && next && getKey && getValue && stringClass && numberClass && booleanClass &&
        doubleValue && booleanValue) ||
      env->ExceptionCheck()) {
    ok = fail("option map: JNI lookup failed");
  }
  while (ok) {
    const jboolean more = env->CallBooleanMethod(iter, hasNext);
    if (env->ExceptionCheck()) {
      ok = fail("option map: reading an entry failed");
      break;
    }
    if (!more) break;
    jobject entry = env->CallObjectMethod(iter, next);
    jobject keyObj = nullptr;
    jobject valObj = nullptr;
    if (!env->ExceptionCheck() && entry) {
      keyObj = env->CallObjectMethod(entry, getKey);
      if (!env->ExceptionCheck()) valObj = env->CallObjectMethod(entry, getValue);
    }
    if (env->ExceptionCheck() || entry == nullptr) {
      ok = fail("option map: reading an entry failed");
    } else if (keyObj == nullptr || !env->IsInstanceOf(keyObj, stringClass)) {
      ok = fail("option map: a key is not a string");
    } else if (valObj != nullptr) {
      const std::string key = JStringToUtf8(env, static_cast<jstring>(keyObj));
      if (env->ExceptionCheck()) {
        ok = fail("option map: reading a key failed");
      } else if (env->IsInstanceOf(valObj, stringClass)) {
        (*out)[key] = OptionValue::String(JStringToUtf8(env, static_cast<jstring>(valObj)));
      } else if (env->IsInstanceOf(valObj, booleanClass)) {
        (*out)[key] = OptionValue::Bool(env->CallBooleanMethod(valObj, booleanValue) == JNI_TRUE);
      } else if (env->IsInstanceOf(valObj, numberClass)) {
        (*out)[key] = OptionValue::Number(env->CallDoubleMethod(valObj, doubleValue));
      } else {
        (*out)[key] = OptionValue::Unsupported();
      }
      if (env->ExceptionCheck()) ok = fail("option map: reading a value failed");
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
