#pragma once

#include <exception>
#include <new>
#include <string>
#include <utility>

#include "../ort/NativeRunGuard.h"

namespace sherpaonnx {

/** Error code of a recognition that ran out of memory (same value as the Kotlin SttErrorCodes). */
inline constexpr const char* kSttErrorOutOfMemory = "STT_OUT_OF_MEMORY";
/** Error code of an init whose paths are invalid (a QNN context binary that is not a file). */
inline constexpr const char* kSttErrorInvalidArgument = "STT_INVALID_ARGUMENT";

/** Why a native recognition call failed. `code` is empty for a general failure. */
struct SttNativeFailure {
  std::string code;
  std::string message;
};

/**
 * Fills *failure without throwing: the handler may run because an allocation just
 * failed, so building the message can fail again (falls back to a short text).
 */
inline void SetSttFailure(SttNativeFailure* failure, bool outOfMemory, const char* what) noexcept {
  if (failure == nullptr) return;
  try {
    if (outOfMemory) {
      *failure = {kSttErrorOutOfMemory, std::string("Not enough memory for speech-to-text: ") + what};
    } else {
      *failure = {"", what};
    }
  } catch (...) {
    failure->code = outOfMemory ? kSttErrorOutOfMemory : "";
    try {
      failure->message.assign(outOfMemory ? "out of memory" : "failed");
    } catch (...) {
    }
  }
}

/**
 * Runs fn(). Returns true when it completed. A C++ exception from the engine
 * must not leave the JNI frame: std::bad_alloc (or an allocation-failure text) becomes
 * STT_OUT_OF_MEMORY, any
 * other std::exception keeps its text, anything else gets a generic message.
 * The catch clauses match because the SDK and the engine libraries share one
 * libc++ (libc++_shared.so).
 */
template <class F>
bool GuardSttNativeRun(SttNativeFailure* failure, F&& fn) {
  try {
    std::forward<F>(fn)();
    return true;
  } catch (const std::bad_alloc& e) {
    SetSttFailure(failure, true, e.what());
  } catch (const std::exception& e) {
    // An allocation failure ONNX Runtime caught and rethrew as text counts too.
    SetSttFailure(failure, IsOutOfMemory(e), e.what());
  } catch (...) {
    if (failure != nullptr) *failure = {"", "Recognition failed"};
  }
  return false;
}

}  // namespace sherpaonnx
