#pragma once

#include <cctype>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <utility>

namespace sherpaonnx {

// Which sherpa-onnx calls throw. Since v2.0.0 every `SherpaOnnxCreate*` function
// (and the cxx-api Create(), which calls them) catches std::exception, bad_alloc and
// Ort::Exception included, logs it and returns NULL; `SherpaOnnxOnlinePunctuationAddPunct`
// and a few other run functions do the same. Those calls practically never throw: a failure shows as
// a null result and the cause only reaches logcat. The run functions without such a
// catch (Decode, Generate, Process, Compute ...) still throw (Ort::Exception,
// std::bad_alloc, std::runtime_error). A C++ exception that leaves a wrapper reaches
// a JNI frame or an Objective-C frame and ends in std::terminate, so every call into
// the engine goes through this guard anyway; the exception text is kept.
// A swallowed out of memory is recovered by the init ladder (ProviderLadder.h,
// TakeAllocationFailure) for allocations through operator new; other null causes
// cannot be told apart (NativeCreateNullMessage).

// The error text for a `SherpaOnnxCreate*` / `Create()` call that returned null.
// Upstream gives no reason (invalid model or config, provider failure, allocation
// failure that did not go through operator new), so the text names the possible causes.
inline std::string NativeCreateNullMessage(const char* operation) {
  return std::string(operation) +
         " failed: the native create returned null (possible causes: invalid model or "
         "config, execution provider failure, out of memory; sherpa-onnx does not report "
         "which, see its log)";
}

// The same for a run function that catches its exception and returns null.
inline std::string NativeRunNullMessage(const char* operation) {
  return std::string(operation) +
         " failed: the native run returned null (possible causes: model or execution "
         "provider failure, out of memory; sherpa-onnx does not report which, see its log)";
}

// True for `<MODULE>_PROVIDER_FAILED: ...`: an engine run that failed under an
// execution provider other than cpu and already names its code
// (ort/ProviderError.h RunEngine). Such a message keeps the code at its start,
// so the guards below pass it on unchanged. Allocation-free and noexcept like
// the out-of-memory detector.
inline bool IsProviderFailureMessage(const char* message) noexcept {
  static constexpr char kSuffix[] = "_PROVIDER_FAILED";
  static constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
  if (message == nullptr || !(message[0] >= 'A' && message[0] <= 'Z')) return false;
  size_t colon = 0;
  for (; message[colon] != '\0'; ++colon) {
    const char c = message[colon];
    if (c == ':') break;
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  if (message[colon] != ':' || message[colon + 1] != ' ') return false;
  if (colon <= kSuffixLen) return false;
  for (size_t i = 0; i < kSuffixLen; ++i) {
    if (message[colon - kSuffixLen + i] != kSuffix[i]) return false;
  }
  return true;
}

inline bool IsProviderFailureMessage(const std::string& message) noexcept {
  return IsProviderFailureMessage(message.c_str());
}

// The `<MODULE>_PROVIDER_FAILED` code a provider failure text starts with, else "". The one
// place that reads that code out of the text: the bridges and workers call this, none parses
// the text itself.
inline std::string ProviderFailureCode(const std::string& message) {
  if (!IsProviderFailureMessage(message)) return std::string();
  return message.substr(0, message.find(':'));
}

// True for a `<MODULE>_PROVIDER_FAILED` code: the suffix with a module prefix in front (a bare
// `_PROVIDER_FAILED` is not a code). The one check every platform path uses.
inline bool IsProviderFailedCode(const std::string& code) noexcept {
  static const std::string kSuffix = "_PROVIDER_FAILED";
  return code.size() > kSuffix.size() &&
         code.compare(code.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0;
}

// The provider a `<MODULE>_PROVIDER_FAILED` text names (`... (execution provider <p>)`, the one
// format ort/ProviderError.h RunEngine writes), "unknown" when it names none. The one reader
// of that text: the pipeline completion and status bridges (`errorProvider`), every provider
// rejection and the Kotlin side (a JNI call) use it; JS reads no text.
inline std::string ProviderFailureProvider(const std::string& message) {
  static const std::string kMarker = "(execution provider ";
  const size_t begin = message.rfind(kMarker);
  if (begin == std::string::npos) return "unknown";
  const size_t from = begin + kMarker.size();
  const size_t end = message.find(')', from);
  if (end == std::string::npos || end == from) return "unknown";
  return message.substr(from, end - from);
}

// ONE detector for "this exception text reports a failed PROCESS allocation",
// used by every C++ path (and mirrored in Kotlin / Objective-C).
//
// The rule (`<MODULE>_OUT_OF_MEMORY` means process memory only):
// - A typed std::bad_alloc (NativeBadAlloc included) is out of memory on every
//   execution provider. The SDK and the engines share one libc++, so the type
//   survives the engine boundary where it is thrown as such.
// - ONNX Runtime turns an allocation failure it caught into a status (and the C++
//   API into an Ort::Exception) whose text names std::bad_alloc (libc++ what() is
//   "std::bad_alloc"; MSVC says "bad allocation") or the CPU arena's "Failed to
//   allocate memory for requested buffer ...". Only that text counts.
// - An accelerator's own device-memory error (Core ML / Neural Engine, an NNAPI
//   driver) says "out of memory" in its own words. That text is NOT matched: such a
//   failure is a provider failure (the init ladder moves on to the next attempt, a
//   run reports `<MODULE>_PROVIDER_FAILED`), and cpu would likely work.
// Case-insensitive, allocation-free and noexcept so it can run inside a handler
// that is itself handling a bad_alloc.
inline bool ContainsIgnoreCase(const char* text, const char* needle) noexcept {
  if (text == nullptr || needle == nullptr || *needle == '\0') return false;
  for (; *text != '\0'; ++text) {
    const char* t = text;
    const char* n = needle;
    while (*t != '\0' && *n != '\0' &&
           std::tolower(static_cast<unsigned char>(*t)) ==
               std::tolower(static_cast<unsigned char>(*n))) {
      ++t;
      ++n;
    }
    if (*n == '\0') return true;
  }
  return false;
}

inline bool IsAllocationFailureText(const char* what) noexcept {
  return ContainsIgnoreCase(what, "bad_alloc") ||
         ContainsIgnoreCase(what, "bad allocation") ||
         ContainsIgnoreCase(what, "failed to allocate memory");
}

inline bool IsAllocationFailureText(const std::string& what) noexcept {
  return IsAllocationFailureText(what.c_str());
}

// True for a std::bad_alloc (typed catches match: the SDK and the engine share
// one libc++) or an exception whose text reports a process allocation failure
// (IsAllocationFailureText).
inline bool IsOutOfMemory(const std::exception& e) noexcept {
  return dynamic_cast<const std::bad_alloc*>(&e) != nullptr ||
         IsAllocationFailureText(e.what());
}

// A std::bad_alloc that carries a message. A wrapper that reports a failure as a
// value (a bool, a status) but must not hide an out-of-memory rethrows one so the
// outer guard (GuardNativeRunReport / JniGuardNativeRun) maps it like any other.
// The text is shared (copying the exception never allocates) and falls back to
// "std::bad_alloc" when even the message cannot be allocated.
class NativeBadAlloc : public std::bad_alloc {
 public:
  explicit NativeBadAlloc(const std::string& message) noexcept {
    try {
      message_ = std::make_shared<const std::string>(message);
    } catch (...) {
    }
  }
  const char* what() const noexcept override {
    return message_ ? message_->c_str() : "std::bad_alloc";
  }

 private:
  std::shared_ptr<const std::string> message_;
};

// Why a guarded call failed. `outOfMemory` is set for std::bad_alloc (or an engine exception whose text reports an allocation failure) so a caller
// can map it to its module's out-of-memory code; `message` is the same text
// GuardNativeRun reports ("<operation> failed: <what()>").
struct NativeRunFailure {
  bool outOfMemory = false;
  std::string message;
};

// Runs fn(). Returns true when it completed. On a C++ exception returns false
// and fills *failure (when non-null): `message` as above (a
// `<MODULE>_PROVIDER_FAILED: ...` text is kept as it is), `outOfMemory` true
// for std::bad_alloc or an allocation-failure text (IsOutOfMemory). The catch clauses match the engine's exceptions because
// the SDK and the engine libraries share one libc++ on Android.
// Fills *failure without ever throwing: the handler may be running because an
// allocation just failed, so building the message can fail again. The flag is set
// first (no allocation); a message that cannot be built falls back to a short
// text that fits the string's inline buffer.
inline void SetNativeFailure(NativeRunFailure* failure, bool outOfMemory,
                             const char* operation, const char* what, const char* suffix = "") noexcept {
  if (failure == nullptr) return;
  failure->outOfMemory = outOfMemory;
  try {
    if (!outOfMemory && IsProviderFailureMessage(what)) {
      failure->message = what;
      return;
    }
    failure->message = std::string(operation) + suffix + " failed: " +
                       (what != nullptr ? what : "unknown C++ exception");
  } catch (...) {
    try {
      failure->message.assign(outOfMemory ? "out of memory" : "failed");
    } catch (...) {
    }
  }
}

template <class F>
bool GuardNativeRunReport(const char* operation, NativeRunFailure* failure,
                          F&& fn, const char* suffix = "") {
  try {
    std::forward<F>(fn)();
    return true;
  } catch (const std::bad_alloc& e) {
    SetNativeFailure(failure, true, operation, e.what(), suffix);
  } catch (const std::exception& e) {
    SetNativeFailure(failure, IsOutOfMemory(e), operation, e.what(), suffix);
  } catch (...) {
    SetNativeFailure(failure, false, operation, nullptr, suffix);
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

// GuardNativeRun that also tells whether fn ran out of memory (std::bad_alloc or
// an allocation-failure text): out of memory keeps the module's own code on every
// execution provider.
template <class F>
bool GuardNativeRun(const char* operation, std::string* error, bool* out_of_memory, F&& fn) {
  NativeRunFailure failure;
  const bool ran = GuardNativeRunReport(operation, &failure, std::forward<F>(fn));
  if (out_of_memory != nullptr) *out_of_memory = !ran && failure.outOfMemory;
  if (!ran && error != nullptr) *error = std::move(failure.message);
  return ran;
}

// GuardNativeRun for a call inside an outer guard that must see out of memory:
// any other failure returns false with *error set, an out-of-memory failure is
// rethrown as NativeBadAlloc carrying the same text. The init provider ladder
// (ProviderLadder.h) builds engines this way, so out of memory ends the ladder
// with the module's <MODULE>_OUT_OF_MEMORY code instead of trying the next step.
template <class F>
bool GuardNativeRunRethrowOom(const char* operation, std::string* error, F&& fn) {
  NativeRunFailure failure;
  if (GuardNativeRunReport(operation, &failure, std::forward<F>(fn))) {
    return true;
  }
  if (failure.outOfMemory) throw NativeBadAlloc(failure.message);
  if (error != nullptr) *error = std::move(failure.message);
  return false;
}

}  // namespace sherpaonnx
