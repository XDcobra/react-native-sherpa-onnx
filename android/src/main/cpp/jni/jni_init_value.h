#pragma once

#include <stdexcept>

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
  jobject result = SoValueToJObject(env, payload);
  if (!result) throw std::runtime_error("Could not convert native init result");
  return result;
}

}  // namespace sherpaonnx
