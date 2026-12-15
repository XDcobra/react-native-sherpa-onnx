#pragma once

/**
 * The JNIEnv of the calling thread for a callback from native code into Kotlin: the thread's own
 * env when it is a Java thread, else the thread is attached for the scope and detached again at
 * its end. `env()` is null when the VM has no env for the thread (the callback is skipped).
 */

#include <jni.h>

namespace sherpaonnx {

class ScopedJniEnv {
 public:
  explicit ScopedJniEnv(JavaVM* vm) : vm_(vm) {
    if (!vm_) return;
    const jint got = vm_->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6);
    if (got == JNI_EDETACHED) {
      if (vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK && env_) {
        attached_ = true;
      } else {
        env_ = nullptr;
      }
    } else if (got != JNI_OK) {
      env_ = nullptr;
    }
  }
  ~ScopedJniEnv() {
    if (attached_) vm_->DetachCurrentThread();
  }
  ScopedJniEnv(const ScopedJniEnv&) = delete;
  ScopedJniEnv& operator=(const ScopedJniEnv&) = delete;

  JNIEnv* env() const { return env_; }

 private:
  JavaVM* vm_ = nullptr;
  JNIEnv* env_ = nullptr;
  bool attached_ = false;
};

}  // namespace sherpaonnx
