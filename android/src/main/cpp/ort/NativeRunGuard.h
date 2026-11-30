#pragma once

#include <cstring>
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

// ONNX Runtime turns an allocation failure it caught into a status (and the C++
// API into an Ort::Exception) whose text names std::bad_alloc or the arena's
// "Failed to allocate memory ..." message, so a failed allocation inside the
// engine is not always a typed std::bad_alloc when it reaches the guard.
inline bool IsAllocationFailureText(const char* what) {
  return what != nullptr && (std::strstr(what, "bad_alloc") != nullptr ||
                             std::strstr(what, "Failed to allocate memory") != nullptr);
}

// True for a std::bad_alloc (typed catches match: the SDK and the engine share
// one libc++) or an exception whose text reports an allocation failure.
inline bool IsOutOfMemory(const std::exception& e) {
  return dynamic_cast<const std::bad_alloc*>(&e) != nullptr ||
         IsAllocationFailureText(e.what());
}

// A std::bad_alloc that carries a message. A wrapper that reports a failure as a
// value (a bool, a status) but must not hide an out-of-memory rethrows one so the
// outer guard (GuardNativeRunReport / JniGuardNativeRun) maps it like any other.
class NativeBadAlloc : public std::bad_alloc {
 public:
  explicit NativeBadAlloc(std::string message) : message_(std::move(message)) {}
  const char* what() const noexcept override { return message_.c_str(); }

 private:
  std::string message_;
};

// Why a guarded call failed. `outOfMemory` is set for std::bad_alloc (or an engine exception whose text reports an allocation failure) so a caller
// can map it to its module's out-of-memory code; `message` is the same text
// GuardNativeRun reports ("<operation> failed: <what()>").
struct NativeRunFailure {
  bool outOfMemory = false;
  std::string message;
};

// Runs fn(). Returns true when it completed. On a C++ exception returns false
// and fills *failure (when non-null): `message` as above, `outOfMemory` true
// for std::bad_alloc or an allocation-failure text (IsOutOfMemory). The catch clauses match the engine's exceptions because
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
      failure->outOfMemory = IsOutOfMemory(e);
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

// Like GuardNativeRun for a module result struct that has `std::string error`
// and `bool outOfMemory`: on a C++ exception sets result->error to the failure
// text and result->outOfMemory for std::bad_alloc, so the caller can report the
// module's <MODULE>_OUT_OF_MEMORY code. Returns true when fn() completed.
template <class Result, class F>
bool GuardNativeRunResult(const char* operation, Result* result, F&& fn) {
  NativeRunFailure failure;
  if (GuardNativeRunReport(operation, &failure, std::forward<F>(fn))) {
    return true;
  }
  result->error = std::move(failure.message);
  result->outOfMemory = failure.outOfMemory;
  return false;
}

}  // namespace sherpaonnx
