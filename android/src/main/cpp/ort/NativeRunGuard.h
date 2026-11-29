#pragma once

#include <exception>
#include <string>
#include <utility>

namespace sherpaonnx {

// sherpa-onnx's C API and the ONNX Runtime C++ API throw (Ort::Exception,
// std::bad_alloc, std::runtime_error ...) from Create / Run / Process /
// Compute / Decode / AddPunct. A C++ exception that leaves a wrapper reaches a
// JNI frame or an Objective-C frame and ends in std::terminate, so every call
// into the engine goes through this guard. The exception text is kept.
inline std::string DescribeNativeException(const char* operation,
                                           const std::exception& e) {
  return std::string(operation) + " failed: " + e.what();
}

inline std::string DescribeUnknownNativeException(const char* operation) {
  return std::string(operation) + " failed: unknown C++ exception";
}

// Runs fn(). Returns true when it completed. On a C++ exception returns false
// and sets *error (when non-null) to "<operation> failed: <what()>".
template <class F>
bool GuardNativeRun(const char* operation, std::string* error, F&& fn) {
  try {
    std::forward<F>(fn)();
    return true;
  } catch (const std::exception& e) {
    if (error != nullptr) *error = DescribeNativeException(operation, e);
  } catch (...) {
    if (error != nullptr) *error = DescribeUnknownNativeException(operation);
  }
  return false;
}

}  // namespace sherpaonnx
