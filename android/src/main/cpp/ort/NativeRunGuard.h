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
inline std::string DescribeNativeException(const char* operation,
                                           const std::exception& e) {
  return std::string(operation) + " failed: " + e.what();
}

inline std::string DescribeUnknownNativeException(const char* operation) {
  return std::string(operation) + " failed: unknown C++ exception";
}

// Why a guarded call failed. `outOfMemory` is set for std::bad_alloc so a caller
// can map it to its module's out-of-memory code; `message` is the same text
// GuardNativeRun reports ("<operation> failed: <what()>").
struct NativeRunFailure {
  bool outOfMemory = false;
  std::string message;
};

// Runs fn(). Returns true when it completed. On a C++ exception returns false
// and fills *failure (when non-null): `message` as above, `outOfMemory` true
// for std::bad_alloc. The catch clauses match the engine's exceptions because
// the SDK and the engine libraries share one libc++ on Android.
template <class F>
bool GuardNativeRunReport(const char* operation, NativeRunFailure* failure,
                          F&& fn) {
  try {
    std::forward<F>(fn)();
    return true;
  } catch (const std::bad_alloc& e) {
    if (failure != nullptr) {
      failure->outOfMemory = true;
      failure->message = DescribeNativeException(operation, e);
    }
  } catch (const std::exception& e) {
    if (failure != nullptr) {
      failure->outOfMemory = false;
      failure->message = DescribeNativeException(operation, e);
    }
  } catch (...) {
    if (failure != nullptr) {
      failure->outOfMemory = false;
      failure->message = DescribeUnknownNativeException(operation);
    }
  }
  return false;
}

// Runs fn(). Returns true when it completed. On a C++ exception returns false
// and sets *error (when non-null) to "<operation> failed: <what()>". Callers
// that need to tell out-of-memory apart use GuardNativeRunReport.
template <class F>
bool GuardNativeRun(const char* operation, std::string* error, F&& fn) {
  NativeRunFailure failure;
  if (GuardNativeRunReport(operation, &failure, std::forward<F>(fn))) {
    return true;
  }
  if (error != nullptr) *error = std::move(failure.message);
  return false;
}

}  // namespace sherpaonnx
