#pragma once

#include <jni.h>

#include <string>
#include <utility>

#include "../ort/NativeRunGuard.h"

namespace sherpaonnx {

// A C++ exception must never leave a JNI entry point (std::terminate aborts
// the whole app). JniGuardNativeRun runs fn(); on a C++ exception it throws a
// java.lang.RuntimeException carrying the original text and returns false, so
// the Kotlin caller rejects its promise like for any other native failure.
inline void JniThrowRuntimeException(JNIEnv* env, const std::string& message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  jclass cls = env->FindClass("java/lang/RuntimeException");
  if (cls != nullptr) {
    env->ThrowNew(cls, message.c_str());
    env->DeleteLocalRef(cls);
  }
}

template <class F>
bool JniGuardNativeRun(JNIEnv* env, const char* operation, F&& fn) {
  std::string error;
  if (GuardNativeRun(operation, &error, std::forward<F>(fn))) return true;
  JniThrowRuntimeException(env, error);
  return false;
}

}  // namespace sherpaonnx
