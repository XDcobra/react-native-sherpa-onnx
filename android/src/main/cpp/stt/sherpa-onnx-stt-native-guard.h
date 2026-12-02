#pragma once

#include <exception>
#include <new>
#include <string>
#include <utility>

#include "../ort/NativeRunGuard.h"

namespace sherpaonnx {

/** Error code of a recognition that ran out of memory (same value as the Kotlin SttErrorCodes). */
inline constexpr const char* kSttErrorOutOfMemory = "STT_OUT_OF_MEMORY";

/** Why a native recognition call failed. `code` is empty for a general failure. */
struct SttNativeFailure {
  std::string code;
  std::string message;
};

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
    if (failure != nullptr) {
      *failure = {kSttErrorOutOfMemory,
                  std::string("Not enough memory for speech-to-text: ") + e.what()};
    }
  } catch (const std::exception& e) {
    if (failure != nullptr) {
      // An allocation failure ONNX Runtime caught and rethrew as text counts too.
      *failure = IsOutOfMemory(e)
          ? SttNativeFailure{kSttErrorOutOfMemory,
                             std::string("Not enough memory for speech-to-text: ") + e.what()}
          : SttNativeFailure{"", e.what()};
    }
  } catch (...) {
    if (failure != nullptr) *failure = {"", "Recognition failed"};
  }
  return false;
}

}  // namespace sherpaonnx
