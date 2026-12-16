#include "jni/jni_put.h"
#include "jni/jni_so_value.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>

#include "jni/jni_utf8.h"

namespace sherpaonnx {
namespace {

constexpr const char* kOutOfMemoryError = "java/lang/OutOfMemoryError";

/** The Java classes / method ids a conversion needs, resolved once. */
struct Boxing {
  jclass outOfMemoryError = nullptr;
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

  bool Init(JNIEnv* env) {
    auto globalClass = [env](const char* name) -> jclass {
      jclass local = env->FindClass(name);
      if (env->ExceptionCheck() || !local) {
        if (local) env->DeleteLocalRef(local);
        return nullptr;
      }
      auto global = static_cast<jclass>(env->NewGlobalRef(local));
      env->DeleteLocalRef(local);
      if (env->ExceptionCheck()) {
        if (global) env->DeleteGlobalRef(global);
        return nullptr;
      }
      return global;
    };
    // Stop on the first failure. Only ref deletion is safe with a pending exception.
    return (outOfMemoryError = globalClass(kOutOfMemoryError)) &&
           (hashMap = globalClass("java/util/HashMap")) &&
           (arrayList = globalClass("java/util/ArrayList")) &&
           (integer = globalClass("java/lang/Integer")) &&
           (longClass = globalClass("java/lang/Long")) &&
           (doubleClass = globalClass("java/lang/Double")) &&
           (boolean = globalClass("java/lang/Boolean")) &&
           (hashMapInit = env->GetMethodID(hashMap, "<init>", "(I)V")) &&
           (hashMapPut = env->GetMethodID(
                hashMap, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;")) &&
           (arrayListInit = env->GetMethodID(arrayList, "<init>", "(I)V")) &&
           (arrayListAdd = env->GetMethodID(arrayList, "add", "(Ljava/lang/Object;)Z")) &&
           (integerValueOf = env->GetStaticMethodID(integer, "valueOf", "(I)Ljava/lang/Integer;")) &&
           (longValueOf = env->GetStaticMethodID(longClass, "valueOf", "(J)Ljava/lang/Long;")) &&
           (doubleValueOf = env->GetStaticMethodID(doubleClass, "valueOf", "(D)Ljava/lang/Double;")) &&
           (booleanValueOf = env->GetStaticMethodID(boolean, "valueOf", "(Z)Ljava/lang/Boolean;")) &&
           !env->ExceptionCheck();
  }

  void Release(JNIEnv* env) {
    for (jclass c : {outOfMemoryError, hashMap, arrayList, integer, longClass, doubleClass, boolean}) {
      if (c) env->DeleteGlobalRef(c);
    }
  }
};

// Bootstrap classes live for the VM lifetime. Publish only a complete cache, so a
// transient failure frees its globals and the next conversion can retry.
Boxing g_boxing;
std::atomic<bool> g_ready{false};
std::mutex g_init_mutex;

bool EnsureBoxing(JNIEnv* env) {
  if (g_ready.load(std::memory_order_acquire)) return true;
  std::lock_guard<std::mutex> lock(g_init_mutex);
  if (g_ready.load(std::memory_order_relaxed)) return true;
  Boxing candidate;
  if (!candidate.Init(env)) {
    candidate.Release(env);
    return false;
  }
  g_boxing = candidate;
  g_ready.store(true, std::memory_order_release);
  return true;
}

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
    case so::Value::Kind::ExplicitNull:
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
    case so::Value::Kind::Float32Array: {
      const auto& items = value.AsFloat32Array();
      if (items.size() > std::numeric_limits<jsize>::max()) return false;
      const auto n = static_cast<jsize>(items.size());
      auto array = env->NewFloatArray(n);
      if (!boxed(array)) return false;
      if (n) {
        env->SetFloatArrayRegion(array, 0, n, items.data());
        if (env->ExceptionCheck()) {
          env->DeleteLocalRef(array);
          *out = nullptr;
          return false;
        }
      }
      return true;
    }
    case so::Value::Kind::Int32Array: {
      const auto& items = value.AsInt32Array();
      if (items.size() > std::numeric_limits<jsize>::max()) return false;
      const auto n = static_cast<jsize>(items.size());
      auto array = env->NewIntArray(n);
      if (!boxed(array)) return false;
      if (n) {
        env->SetIntArrayRegion(array, 0, n, items.data());
        if (env->ExceptionCheck()) {
          env->DeleteLocalRef(array);
          *out = nullptr;
          return false;
        }
      }
      return true;
    }
    case so::Value::Kind::Int64Array: {
      const auto& items = value.AsInt64Array();
      if (items.size() > std::numeric_limits<jsize>::max()) return false;
      const auto n = static_cast<jsize>(items.size());
      auto array = env->NewLongArray(n);
      if (!boxed(array)) return false;
      if (n) {
        static_assert(sizeof(jlong) == sizeof(int64_t));
        env->SetLongArrayRegion(array, 0, n, reinterpret_cast<const jlong*>(items.data()));
        if (env->ExceptionCheck()) {
          env->DeleteLocalRef(array);
          *out = nullptr;
          return false;
        }
      }
      return true;
    }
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

bool PutLocal(JNIEnv* env, jobject map, jmethodID put, const char* key, jobject value) {
  jstring name = env->ExceptionCheck() ? nullptr : env->NewStringUTF(key);
  const bool ready = name && !env->ExceptionCheck();
  if (ready) {
    jobject previous = env->CallObjectMethod(map, put, name, value);
    if (previous) env->DeleteLocalRef(previous);
  }
  if (name) env->DeleteLocalRef(name);
  if (value) env->DeleteLocalRef(value);
  return ready && !env->ExceptionCheck();
}

bool PutString(JNIEnv* env, jobject map, jmethodID put, const char* key, const std::string& value,
               bool keepEmpty) {
  if (env->ExceptionCheck()) return false;
  if (!keepEmpty && value.empty()) return PutLocal(env, map, put, key, nullptr);
  auto text = NewJStringUtf8(env, value);
  return text && PutLocal(env, map, put, key, text);
}

// Reuse the converter's VM cache, including for the Long fields that must stay
// Long even when the value would fit into an Integer.
bool PutBoolean(JNIEnv* env, jobject map, jmethodID put, const char* key, bool value) {
  if (env->ExceptionCheck() || !EnsureBoxing(env)) return false;
  auto boxed = env->CallStaticObjectMethod(g_boxing.boolean, g_boxing.booleanValueOf, value ? JNI_TRUE : JNI_FALSE);
  return boxed && PutLocal(env, map, put, key, boxed);
}

bool PutInt(JNIEnv* env, jobject map, jmethodID put, const char* key, jint value) {
  if (env->ExceptionCheck() || !EnsureBoxing(env)) return false;
  auto boxed = env->CallStaticObjectMethod(g_boxing.integer, g_boxing.integerValueOf, value);
  return boxed && PutLocal(env, map, put, key, boxed);
}

bool PutLong(JNIEnv* env, jobject map, jmethodID put, const char* key, jlong value) {
  if (env->ExceptionCheck() || !EnsureBoxing(env)) return false;
  auto boxed = env->CallStaticObjectMethod(g_boxing.longClass, g_boxing.longValueOf, value);
  return boxed && PutLocal(env, map, put, key, boxed);
}

bool PutDouble(JNIEnv* env, jobject map, jmethodID put, const char* key, jdouble value) {
  if (env->ExceptionCheck() || !EnsureBoxing(env)) return false;
  auto boxed = env->CallStaticObjectMethod(g_boxing.doubleClass, g_boxing.doubleValueOf, value);
  return boxed && PutLocal(env, map, put, key, boxed);
}

bool PutStringList(JNIEnv* env, jobject map, jmethodID put, const char* key,
                   const std::vector<std::string>& strings) {
  if (env->ExceptionCheck() || strings.size() > std::numeric_limits<jsize>::max() || !EnsureBoxing(env)) {
    return false;
  }
  auto list = env->NewObject(g_boxing.arrayList, g_boxing.arrayListInit, static_cast<jint>(strings.size()));
  if (env->ExceptionCheck() || !list) {
    if (list) env->DeleteLocalRef(list);
    return false;
  }
  for (const auto& item : strings) {
    auto text = NewJStringUtf8(env, item);
    const bool added = text && !env->ExceptionCheck() && env->CallBooleanMethod(list, g_boxing.arrayListAdd, text);
    if (text) env->DeleteLocalRef(text);
    if (env->ExceptionCheck() || !added) {
      env->DeleteLocalRef(list);
      return false;
    }
  }
  return PutLocal(env, map, put, key, list);
}

bool PutLongArray(JNIEnv* env, jobject map, jmethodID put, const char* key,
                  const std::vector<int64_t>& values) {
  if (env->ExceptionCheck() || values.size() > std::numeric_limits<jsize>::max()) return false;
  const auto n = static_cast<jsize>(values.size());
  auto array = env->NewLongArray(n);
  if (array && !env->ExceptionCheck() && n) {
    env->SetLongArrayRegion(array, 0, n, reinterpret_cast<const jlong*>(values.data()));
  }
  // PutLocal also releases the array when allocation or the region copy raised an exception.
  return array && PutLocal(env, map, put, key, array);
}

bool PutFloatArray(JNIEnv* env, jobject map, jmethodID put, const char* key,
                   const std::vector<float>& values) {
  if (env->ExceptionCheck() || values.size() > std::numeric_limits<jsize>::max()) return false;
  const auto n = static_cast<jsize>(values.size());
  auto array = env->NewFloatArray(n);
  if (array && !env->ExceptionCheck() && n) env->SetFloatArrayRegion(array, 0, n, values.data());
  return array && PutLocal(env, map, put, key, array);
}

void ReleaseSoValueJniCache(JNIEnv* env) {
  g_boxing.Release(env);
  g_boxing = {};
  g_ready.store(false, std::memory_order_release);
}

jobject SoValueToJObject(JNIEnv* env, const so::Value& value, bool* ok, bool* outOfMemory) {
  jobject out = nullptr;
  if (outOfMemory) *outOfMemory = false;
  if (env->ExceptionCheck()) {
    if (ok) *ok = false;
    return nullptr;
  }
  const bool ready = EnsureBoxing(env);
  const bool success = ready && Convert(env, g_boxing, value, &out);
  if (!success && env->ExceptionCheck()) {
    // Save the throwable first. IsInstanceOf may only run once the exception is cleared.
    jthrowable failure = outOfMemory ? env->ExceptionOccurred() : nullptr;
    env->ExceptionClear();
    if (failure) {
      // Cache initialization itself can fail. Never read a partially initialized cache.
      jclass oom = ready ? g_boxing.outOfMemoryError : env->FindClass(kOutOfMemoryError);
      if (!env->ExceptionCheck() && oom) *outOfMemory = env->IsInstanceOf(failure, oom);
      if (env->ExceptionCheck()) env->ExceptionClear();
      if (!ready && oom) env->DeleteLocalRef(oom);
      env->DeleteLocalRef(failure);
    }
  }
  if (ok) *ok = success;
  return success ? out : nullptr;
}

}  // namespace sherpaonnx
