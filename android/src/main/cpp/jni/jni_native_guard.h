#pragma once

#include <jni.h>

#include <string>
#include <utility>

#include "../ort/NativeRunGuard.h"
#include "jni_coded.h"

namespace sherpaonnx {

// A C++ exception must never leave a JNI entry point (std::terminate aborts
// the whole app). JniGuardNativeRun runs fn(); on a C++ exception it throws a
// java.lang.RuntimeException carrying the original text and returns false, so
// the Kotlin caller rejects its promise like for any other native failure. A
// std::bad_alloc throws com.sherpaonnx.errors.NativeOutOfMemoryException (a
// RuntimeException) instead, so the Kotlin caller can map it to its module's
// <MODULE>_OUT_OF_MEMORY code.
// Key of a result map (a module's HashMap result) that is set to true when the
// native call failed with std::bad_alloc. The Kotlin side maps it to the module's
// <MODULE>_OUT_OF_MEMORY code (errors/NativeFailures.kt). The key name is
// referenced from Kotlin.
inline constexpr const char* kJniOutOfMemoryKey = "outOfMemory";

inline void JniThrowRuntimeException(JNIEnv* env, const std::string& message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  jclass cls = env->FindClass("java/lang/RuntimeException");
  if (cls != nullptr) {
    env->ThrowNew(cls, message.c_str());
    env->DeleteLocalRef(cls);
  }
}

inline void JniThrowOutOfMemory(JNIEnv* env, const std::string& message) {
  if (env == nullptr || env->ExceptionCheck()) return;
  jclass cls = env->FindClass("com/sherpaonnx/errors/NativeOutOfMemoryException");
  if (cls == nullptr) {
    // Class lookup failed (pending NoClassDefFoundError): fall back to the
    // generic exception so the failure still reaches Kotlin.
    env->ExceptionClear();
    JniThrowRuntimeException(env, message);
    return;
  }
  env->ThrowNew(cls, message.c_str());
  env->DeleteLocalRef(cls);
}

// Throws the Java exception for a failed guarded call. A run that failed off cpu crosses as
// NativeCodedException with its `<MODULE>_PROVIDER_FAILED` code (the shared provider look), so
// Kotlin reads the code from the exception, never from the text.
inline void JniThrowNativeFailure(JNIEnv* env, const NativeRunFailure& failure) {
  if (failure.outOfMemory) {
    JniThrowOutOfMemory(env, failure.message);
    return;
  }
  const std::string providerCode = ProviderFailureCode(failure.message);
  if (!providerCode.empty()) {
    JniThrowCoded(env, providerCode.c_str(), failure.message);
  } else {
    JniThrowRuntimeException(env, failure.message);
  }
}

template <class F>
bool JniGuardNativeRun(JNIEnv* env, const char* operation, F&& fn) {
  NativeRunFailure failure;
  if (GuardNativeRunReport(operation, &failure, std::forward<F>(fn))) {
    return true;
  }
  JniThrowNativeFailure(env, failure);
  return false;
}

}  // namespace sherpaonnx
