#pragma once

#include <exception>
#include <new>
#include <string>
#include <utility>

namespace sherpaonnx {

// sherpa-onnx's C API and the ONNX Runtime C++ API throw (Ort::Exception,
// std::bad_alloc, std::runtime_error ...) from Create / Run / Process /
// Compute / Decode / AddPunct. A C++ exception that leaves a wrapper reaches a
// JNI frame or an Objective-C frame and ends in std::terminate, so every call
// into the engine goes through this guard. The exception text is kept.
// True for `<MODULE>_PROVIDER_FAILED: ...`: an engine run that failed under an
// execution provider other than cpu and already names its code
// (ort/ProviderError.h RunEngine). Such a message keeps the code at its start.
inline bool IsProviderFailureMessage(const std::string& message) {
  static const std::string kSuffix = "_PROVIDER_FAILED";
  const size_t colon = message.find(": ");
  if (colon == std::string::npos || colon <= kSuffix.size()) return false;
  if (message.compare(colon - kSuffix.size(), kSuffix.size(), kSuffix) != 0) return false;
  for (size_t i = 0; i < colon; ++i) {
    const char c = message[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return message[0] >= 'A' && message[0] <= 'Z';
}

inline std::string DescribeNativeException(const char* operation,
                                           const std::exception& e) {
  if (IsProviderFailureMessage(e.what())) return e.what();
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

// GuardNativeRun that also tells whether fn ran out of memory (std::bad_alloc):
// out of memory keeps the module's own code on every execution provider.
template <class F>
bool GuardNativeRun(const char* operation, std::string* error, bool* out_of_memory, F&& fn) {
  if (out_of_memory != nullptr) *out_of_memory = false;
  try {
    std::forward<F>(fn)();
    return true;
  } catch (const std::bad_alloc& e) {
    if (out_of_memory != nullptr) *out_of_memory = true;
    if (error != nullptr) *error = DescribeNativeException(operation, e);
  } catch (const std::exception& e) {
    if (error != nullptr) *error = DescribeNativeException(operation, e);
  } catch (...) {
    if (error != nullptr) *error = DescribeUnknownNativeException(operation);
  }
  return false;
}

}  // namespace sherpaonnx
