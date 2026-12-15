#pragma once

#include <utility>

#include "jni/jni_native_guard.h"
#include "jni/jni_so_value.h"

namespace sherpaonnx {

// Guard both C++ allocations in the builder and Java allocations in the converter.
// Every result here must be a non-null map or list.
template <class Build>
jobject JniResult(JNIEnv* env, const char* operation, Build&& build) {
  jobject out = nullptr;
  if (!JniGuardNativeRun(env, operation, [&] {
        const auto value = build();
        if (env->ExceptionCheck()) return;
        bool oom = false;
        out = SoValueToJObject(env, value, nullptr, &oom);
        if (oom) JniThrowOutOfMemory(env, "Out of memory converting native result");
        else if (!out) JniThrowRuntimeException(env, "Native result conversion failed");
      })) return nullptr;
  return out;
}

// Result-only builders use the conversion label. Callers that run a model inside
// the builder supply the operation so a run failure identifies the failed work.
template <class Build>
jobject JniResult(JNIEnv* env, Build&& build) {
  return JniResult(env, "Native result construction", std::forward<Build>(build));
}

// Flat JNI-only control fields. On success Kotlin removes success before resolving the payload.
template <class Result>
so::Value JniComputeFailure(const Result& result, const char* oom, const char* fallback) {
  auto out = so::Value::MakeMap();
  out.Set("success", so::Value::Bool(false));
  out.Set("error", so::Value::String(result.error));
  const auto& code = result.errorCode;
  out.Set("errorCode", so::Value::String(result.outOfMemory ? oom : code.empty() ? fallback : code));
  if (result.outOfMemory) out.Set(kJniOutOfMemoryKey, so::Value::Bool(true));
  return out;
}

}  // namespace sherpaonnx
