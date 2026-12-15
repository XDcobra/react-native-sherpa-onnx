#pragma once

/**
 * The one way a coded native failure crosses JNI: a Kotlin exception that carries code and
 * message apart (`com.sherpaonnx.errors.NativeCodedException`), so Kotlin rejects with
 * `promise.reject(e.code, e.message)` and never parses error text. A success throws nothing
 * and costs nothing.
 *
 * The class is looked up once (JniCodedInit, from JNI_OnLoad) and kept as a global ref, so a
 * throw from a native-attached thread cannot hit NoClassDefFoundError. Return from the entry
 * point at once after a throw.
 */

#include <jni.h>

#include <atomic>
#include <mutex>
#include <string>

#include "../common/SoError.h"
#include "jni_utf8.h"

namespace sherpaonnx {

inline constexpr const char *kNativeCodedExceptionClass = "com/sherpaonnx/errors/NativeCodedException";

namespace jni_coded_detail {
inline std::atomic<bool> g_ready{false};
inline std::mutex g_initMutex;
inline jclass g_class = nullptr;  // global ref
inline jmethodID g_ctor = nullptr;
/** `(code, message, bufferId, bufferRole, bufferKind)`: a failed buffer check of a start. */
inline jmethodID g_ctorBuffer = nullptr;
}  // namespace jni_coded_detail

/**
 * Caches a global ref of the exception class and its two constructors, so a throw
 * does no lookup. Call it from JNI_OnLoad (the loading class's loader sees the app class); a
 * throw that finds the cache empty tries it once more on the entry thread. Returns false, with
 * the lookup error pending, when the class or constructor is missing.
 */
inline bool JniCodedInit(JNIEnv *env) {
  using namespace jni_coded_detail;
  if (g_ready.load(std::memory_order_acquire)) return true;
  if (env == nullptr) return false;
  std::lock_guard<std::mutex> lock(g_initMutex);
  if (g_ready.load(std::memory_order_relaxed)) return true;
  jclass local = env->FindClass(kNativeCodedExceptionClass);
  if (local == nullptr) return false;  // NoClassDefFoundError is pending
  jmethodID ctor = env->GetMethodID(local, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
  jmethodID ctorBuffer =
      ctor == nullptr
          ? nullptr
          : env->GetMethodID(local, "<init>",
                             "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
                             "Ljava/lang/String;Ljava/lang/String;)V");
  if (ctor == nullptr || ctorBuffer == nullptr) {
    env->DeleteLocalRef(local);
    return false;  // NoSuchMethodError is pending
  }
  jclass global = static_cast<jclass>(env->NewGlobalRef(local));
  env->DeleteLocalRef(local);
  if (global == nullptr) return false;
  g_class = global;
  g_ctor = ctor;
  g_ctorBuffer = ctorBuffer;
  g_ready.store(true, std::memory_order_release);
  return true;
}

namespace jni_coded_detail {
/** Consumes the two local refs, including when message allocation failed. */
inline void ThrowWithStrings(JNIEnv *env, jclass cls, jmethodID ctor, jstring jcode, jstring jmsg) {
  if (jmsg == nullptr) {
    env->DeleteLocalRef(jcode);
    return;
  }
  jobject ex = env->NewObject(cls, ctor, jcode, jmsg);
  if (ex != nullptr) {
    env->Throw(static_cast<jthrowable>(ex));
    env->DeleteLocalRef(ex);
  }
  env->DeleteLocalRef(jcode);
  env->DeleteLocalRef(jmsg);
}

/** Builds and throws `new <cls>(code, message)`; cleans up and leaves the error pending on failure. */
inline void NewAndThrow(JNIEnv *env, jclass cls, jmethodID ctor, const char *code,
                        const std::string &message) {
  jstring jcode = NewJStringUtf8(env, code != nullptr ? code : "");
  if (jcode == nullptr) return;  // OutOfMemoryError is pending
  jstring jmsg = NewJStringUtf8(env, message);
  ThrowWithStrings(env, cls, ctor, jcode, jmsg);
}

/** Throws `new NativeCodedException(code, message, bufferId, bufferRole, bufferKind)`. */
inline void NewAndThrowBuffer(JNIEnv *env, const SoError &error) {
  jstring parts[5] = {};
  parts[0] = NewJStringUtf8(env, error.code != nullptr ? error.code : "");
  if (parts[0] != nullptr) parts[1] = NewJStringUtf8(env, error.message);
  if (parts[1] != nullptr) parts[2] = NewJStringUtf8(env, error.bufferId);
  if (parts[2] != nullptr) parts[3] = NewJStringUtf8(env, error.bufferRole);
  if (parts[3] != nullptr) {
    parts[4] = NewJStringUtf8(env, error.bufferKind != nullptr ? error.bufferKind : "");
  }
  // A null part means OutOfMemoryError is pending.
  if (parts[4] != nullptr) {
    jobject ex =
        env->NewObject(g_class, g_ctorBuffer, parts[0], parts[1], parts[2], parts[3], parts[4]);
    if (ex != nullptr) {
      env->Throw(static_cast<jthrowable>(ex));
      env->DeleteLocalRef(ex);
    }
  }
  for (jstring p : parts) {
    if (p != nullptr) env->DeleteLocalRef(p);
  }
}
}  // namespace jni_coded_detail

/**
 * Throws `new NativeCodedException(String code, String message)`. Does nothing when an
 * exception is already pending. With the class cached (JniCodedInit) the failure path does no
 * lookup, so it is safe on any attached thread.
 */
inline void JniThrowCoded(JNIEnv *env, const char *code, const std::string &message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  if (!JniCodedInit(env)) return;
  jni_coded_detail::NewAndThrow(env, jni_coded_detail::g_class, jni_coded_detail::g_ctor, code,
                                message);
}

/** Last resort after a native allocation failure. Only for fixed ASCII codes and messages. */
inline void JniThrowCodedAscii(JNIEnv *env, const char *code, const char *message) noexcept {
  if (env == nullptr || env->ExceptionCheck()) return;
  using namespace jni_coded_detail;
  if (!g_ready.load(std::memory_order_acquire)) {
    // No cached constructor from JNI_OnLoad. Leave a Java exception pending even then.
    if (jclass cls = env->FindClass("java/lang/RuntimeException")) {
      env->ThrowNew(cls, message);
      env->DeleteLocalRef(cls);
    }
    return;
  }
  jstring jcode = env->NewStringUTF(code);
  if (jcode != nullptr) ThrowWithStrings(env, g_class, g_ctor, jcode, env->NewStringUTF(message));
}

/**
 * Same for another exception class with a `(String, String)` constructor. Looks the class up on
 * each call, so call it on a JNI entry thread (FindClass resolves the app class loader there).
 * When the class or constructor cannot be found that lookup error stays pending.
 */
inline void JniThrowCodedAs(JNIEnv *env, const char *exceptionClass, const char *code,
                            const std::string &message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  jclass cls = env->FindClass(exceptionClass);
  if (cls == nullptr) return;  // NoClassDefFoundError is pending
  jmethodID ctor = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
  if (ctor != nullptr) jni_coded_detail::NewAndThrow(env, cls, ctor, code, message);
  env->DeleteLocalRef(cls);
}

}  // namespace sherpaonnx

/**
 * Throws `NativeCodedException(code, message)`, with the failing buffer (id, role, kind) when a
 * start check failed; returns false (nothing thrown) on success.
 */
inline bool so_throw_coded(JNIEnv *env, const SoError &error) {
  if (!error) return false;
  if (error.bufferRole == nullptr) {
    sherpaonnx::JniThrowCoded(env, error.code, error.message);
    return true;
  }
  if (env == nullptr || env->ExceptionCheck()) return true;
  if (!sherpaonnx::JniCodedInit(env)) return true;
  sherpaonnx::jni_coded_detail::NewAndThrowBuffer(env, error);
  return true;
}

/** Same for a caught `SoCodedError` (with the buffer it names, if any). */
inline void so_throw_coded(JNIEnv *env, const SoCodedError &error) {
  if (error.bufferRole() == nullptr) {
    sherpaonnx::JniThrowCoded(env, error.code().c_str(), error.message());
    return;
  }
  SoError coded;
  coded.code = error.code().c_str();
  coded.message = error.message();
  coded.bufferId = error.bufferId();
  coded.bufferRole = error.bufferRole();
  coded.bufferKind = error.bufferKind();
  so_throw_coded(env, coded);
}
