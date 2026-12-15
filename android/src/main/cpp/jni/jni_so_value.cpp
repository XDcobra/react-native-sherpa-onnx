#include "jni/jni_so_value.h"

#include <cstdint>
#include <limits>

#include "jni/jni_utf8.h"

namespace sherpaonnx {
namespace {

/** The Java classes / method ids a conversion needs, resolved once. */
struct Boxing {
  jclass hashMap = nullptr;
  jmethodID hashMapInit = nullptr;
  jmethodID hashMapPut = nullptr;
  jclass arrayList = nullptr;
  jmethodID arrayListInit = nullptr;
  jmethodID arrayListAdd = nullptr;
  jclass integer = nullptr;
  jmethodID integerValueOf = nullptr;
  jclass longClass = nullptr;
  jmethodID longValueOf = nullptr;
  jclass doubleClass = nullptr;
  jmethodID doubleValueOf = nullptr;
  jclass boolean = nullptr;
  jmethodID booleanValueOf = nullptr;

  bool ok = false;

  explicit Boxing(JNIEnv* env) {
    hashMap = env->FindClass("java/util/HashMap");
    arrayList = env->FindClass("java/util/ArrayList");
    integer = env->FindClass("java/lang/Integer");
    longClass = env->FindClass("java/lang/Long");
    doubleClass = env->FindClass("java/lang/Double");
    boolean = env->FindClass("java/lang/Boolean");
    if (!hashMap || !arrayList || !integer || !longClass || !doubleClass || !boolean) return;
    hashMapInit = env->GetMethodID(hashMap, "<init>", "(I)V");
    hashMapPut = env->GetMethodID(
        hashMap, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    arrayListInit = env->GetMethodID(arrayList, "<init>", "(I)V");
    arrayListAdd = env->GetMethodID(arrayList, "add", "(Ljava/lang/Object;)Z");
    integerValueOf = env->GetStaticMethodID(integer, "valueOf", "(I)Ljava/lang/Integer;");
    longValueOf = env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;");
    doubleValueOf = env->GetStaticMethodID(doubleClass, "valueOf", "(D)Ljava/lang/Double;");
    booleanValueOf = env->GetStaticMethodID(boolean, "valueOf", "(Z)Ljava/lang/Boolean;");
    ok = hashMapInit && hashMapPut && arrayListInit && arrayListAdd && integerValueOf &&
         longValueOf && doubleValueOf && booleanValueOf;
  }

  void Release(JNIEnv* env) {
    for (jclass c : {hashMap, arrayList, integer, longClass, doubleClass, boolean}) {
      if (c) env->DeleteLocalRef(c);
    }
  }
};

jobject Convert(JNIEnv* env, const Boxing& b, const so::Value& value) {
  switch (value.kind()) {
    case so::Value::Kind::Null:
      return nullptr;
    case so::Value::Kind::Bool:
      return env->CallStaticObjectMethod(b.boolean, b.booleanValueOf,
                                         value.AsBool() ? JNI_TRUE : JNI_FALSE);
    case so::Value::Kind::Int: {
      const int64_t v = value.AsInt();
      if (v >= std::numeric_limits<jint>::min() && v <= std::numeric_limits<jint>::max()) {
        return env->CallStaticObjectMethod(b.integer, b.integerValueOf, static_cast<jint>(v));
      }
      return env->CallStaticObjectMethod(b.longClass, b.longValueOf, static_cast<jlong>(v));
    }
    case so::Value::Kind::Double:
      return env->CallStaticObjectMethod(b.doubleClass, b.doubleValueOf,
                                         static_cast<jdouble>(value.AsDouble()));
    case so::Value::Kind::String:
      return NewJStringUtf8(env, value.AsString());
    case so::Value::Kind::Array: {
      const auto& items = value.AsArray();
      jobject list = env->NewObject(b.arrayList, b.arrayListInit, static_cast<jint>(items.size()));
      if (!list) return nullptr;
      for (const auto& item : items) {
        jobject child = Convert(env, b, item);
        env->CallBooleanMethod(list, b.arrayListAdd, child);
        if (child) env->DeleteLocalRef(child);
      }
      return list;
    }
    case so::Value::Kind::Map: {
      const auto& entries = value.AsMap();
      jobject map = env->NewObject(b.hashMap, b.hashMapInit, static_cast<jint>(entries.size() * 2));
      if (!map) return nullptr;
      for (const auto& entry : entries) {
        if (entry.second.IsNull()) continue;
        jobject child = Convert(env, b, entry.second);
        if (!child) continue;
        jstring key = env->NewStringUTF(entry.first.c_str());
        jobject previous = env->CallObjectMethod(map, b.hashMapPut, key, child);
        if (previous) env->DeleteLocalRef(previous);
        env->DeleteLocalRef(key);
        env->DeleteLocalRef(child);
      }
      return map;
    }
  }
  return nullptr;
}

}  // namespace

jobject SoValueToJObject(JNIEnv* env, const so::Value& value) {
  Boxing boxing(env);
  jobject out = nullptr;
  if (boxing.ok) out = Convert(env, boxing, value);
  boxing.Release(env);
  return out;
}

}  // namespace sherpaonnx
