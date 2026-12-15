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

/**
 * Converts one node into `*out` (a new local ref, or null for a Null value). Returns false when
 * the VM could not build it: a JNI call left an exception pending (out of memory, a failed
 * boxing call) or returned null for a non-null value. Every JNI call is checked and a failed
 * node unwinds at once, so no child is ever dropped silently: the whole conversion fails.
 */
bool Convert(JNIEnv* env, const Boxing& b, const so::Value& value, jobject* out) {
  *out = nullptr;
  // A boxing call that threw or returned null for a non-null value is a failed node.
  const auto boxed = [&](jobject result) {
    if (env->ExceptionCheck()) {
      if (result) env->DeleteLocalRef(result);
      return false;
    }
    *out = result;
    return result != nullptr;
  };
  switch (value.kind()) {
    case so::Value::Kind::Null:
      return true;
    case so::Value::Kind::Bool:
      return boxed(env->CallStaticObjectMethod(b.boolean, b.booleanValueOf,
                                               value.AsBool() ? JNI_TRUE : JNI_FALSE));
    case so::Value::Kind::Int: {
      const int64_t v = value.AsInt();
      if (v >= std::numeric_limits<jint>::min() && v <= std::numeric_limits<jint>::max()) {
        return boxed(
            env->CallStaticObjectMethod(b.integer, b.integerValueOf, static_cast<jint>(v)));
      }
      return boxed(env->CallStaticObjectMethod(b.longClass, b.longValueOf, static_cast<jlong>(v)));
    }
    case so::Value::Kind::Double:
      return boxed(env->CallStaticObjectMethod(b.doubleClass, b.doubleValueOf,
                                               static_cast<jdouble>(value.AsDouble())));
    case so::Value::Kind::String:
      return boxed(NewJStringUtf8(env, value.AsString()));
    case so::Value::Kind::Array: {
      const auto& items = value.AsArray();
      jobject list = env->NewObject(b.arrayList, b.arrayListInit, static_cast<jint>(items.size()));
      if (!boxed(list)) return false;
      for (const auto& item : items) {
        jobject child = nullptr;
        if (!Convert(env, b, item, &child)) {
          env->DeleteLocalRef(list);
          *out = nullptr;
          return false;
        }
        env->CallBooleanMethod(list, b.arrayListAdd, child);
        if (child) env->DeleteLocalRef(child);
        if (env->ExceptionCheck()) {
          env->DeleteLocalRef(list);
          *out = nullptr;
          return false;
        }
      }
      return true;
    }
    case so::Value::Kind::Map: {
      const auto& entries = value.AsMap();
      jobject map = env->NewObject(b.hashMap, b.hashMapInit, static_cast<jint>(entries.size() * 2));
      if (!boxed(map)) return false;
      for (const auto& entry : entries) {
        if (entry.second.IsNull()) continue;  // a Null entry is an absent key
        jobject child = nullptr;
        jstring key = nullptr;
        bool ok = Convert(env, b, entry.second, &child);
        if (ok) {
          key = NewJStringUtf8(env, entry.first);  // lenient, like every other string
          ok = key != nullptr && !env->ExceptionCheck();
        }
        if (ok) {
          jobject previous = env->CallObjectMethod(map, b.hashMapPut, key, child);
          if (previous) env->DeleteLocalRef(previous);
          ok = !env->ExceptionCheck();
        }
        if (key) env->DeleteLocalRef(key);
        if (child) env->DeleteLocalRef(child);
        if (!ok) {
          env->DeleteLocalRef(map);
          *out = nullptr;
          return false;
        }
      }
      return true;
    }
  }
  return false;
}

}  // namespace

jobject SoValueToJObject(JNIEnv* env, const so::Value& value, bool* ok) {
  Boxing boxing(env);
  jobject out = nullptr;
  bool success = false;
  if (boxing.ok) success = Convert(env, boxing, value, &out);
  boxing.Release(env);
  // A failed conversion leaves no exception behind: the caller reports one coded error.
  if (!success && env->ExceptionCheck()) env->ExceptionClear();
  if (ok) *ok = success;
  return success ? out : nullptr;
}

}  // namespace sherpaonnx
