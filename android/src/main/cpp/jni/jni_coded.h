#pragma once

/**
 * The one way a coded native failure crosses JNI: a Kotlin exception that carries code and
 * message apart (`com.sherpaonnx.errors.NativeCodedException`), so Kotlin rejects with
 * `promise.reject(e.code, e.message)` and never parses error text. A success throws nothing
 * and costs nothing.
 *
 * Call it on the JNI entry thread (FindClass resolves the app class loader there), then return
 * from the entry point at once.
 */

#include <jni.h>

#include <string>

#include "../common/SoError.h"
#include "jni_utf8.h"

namespace sherpaonnx {

inline constexpr const char *kNativeCodedExceptionClass = "com/sherpaonnx/errors/NativeCodedException";

/**
 * Throws `new <exceptionClass>(String code, String message)`. Does nothing when an exception is
 * already pending; when the class or constructor cannot be found that lookup error stays pending.
 */
inline void JniThrowCodedAs(JNIEnv *env, const char *exceptionClass, const char *code,
                            const std::string &message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  jclass cls = env->FindClass(exceptionClass);
  if (cls == nullptr) return;  // NoClassDefFoundError is pending
  jmethodID ctor = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
  if (ctor != nullptr) {
    jstring jcode = NewJStringUtf8(env, code != nullptr ? code : "");
    jstring jmsg = NewJStringUtf8(env, message);
    jobject ex = env->NewObject(cls, ctor, jcode, jmsg);
    if (ex != nullptr) env->Throw(static_cast<jthrowable>(ex));
    if (jcode) env->DeleteLocalRef(jcode);
    if (jmsg) env->DeleteLocalRef(jmsg);
    if (ex) env->DeleteLocalRef(ex);
  }
  env->DeleteLocalRef(cls);
}

}  // namespace sherpaonnx

/** Throws `NativeCodedException(code, message)`; returns false (nothing thrown) on success. */
inline bool so_throw_coded(JNIEnv *env, const SoError &error) {
  if (!error) return false;
  sherpaonnx::JniThrowCodedAs(env, sherpaonnx::kNativeCodedExceptionClass, error.code,
                              error.message);
  return true;
}

/** Same for a caught `SoCodedError`. */
inline void so_throw_coded(JNIEnv *env, const SoCodedError &error) {
  sherpaonnx::JniThrowCodedAs(env, sherpaonnx::kNativeCodedExceptionClass, error.code().c_str(),
                              error.message());
}
