#pragma once

#include <new>
#include <stdexcept>

#include "jni/jni_native_guard.h"
#include "jni/jni_so_value.h"

namespace sherpaonnx {

// Call inside the registry load callback. A conversion failure must discard the candidate
// before publication, without racing a later init or destroy of the same id.
inline jobject JniInitSuccess(JNIEnv* env, so::Value payload) {
  if (payload.kind() != so::Value::Kind::Map) {
    throw std::logic_error("Expected an init result map");
  }
  // Some engines also expose success to JS. For the others it is a private JNI flag.
  bool hasSuccess = false;
  for (const auto& [key, value] : payload.AsMap()) {
    if (key != "success") continue;
    if (hasSuccess || value.kind() != so::Value::Kind::Bool || !value.AsBool()) {
      throw std::logic_error("Invalid init success flag");
    }
    hasSuccess = true;
  }
  if (!hasSuccess) payload.Set("success", so::Value::Bool(true));
  bool oom = false;
  jobject result = SoValueToJObject(env, payload, nullptr, &oom);
  if (oom) {
    JniThrowOutOfMemory(env, "Out of memory converting native init result");
    // Unwind the load callback too, so the registry discards the candidate.
    throw std::bad_alloc();
  }
  if (!result) throw std::runtime_error("Could not convert native init result");
  return result;
}

}  // namespace sherpaonnx
