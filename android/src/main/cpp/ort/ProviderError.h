/**
 * Run failures after init under an execution provider other than cpu
 * (CoreML, NNAPI, XNNPACK, ...) reject with `<MODULE>_PROVIDER_FAILED`; the
 * provider goes into the message and into the rejection's details
 * (`userInfo.provider`), so the app can re-create the engine on cpu.
 */
#pragma once

#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ort/NativeRunGuard.h"
#include "../common/SoError.h"
#include "ort/ProviderLadder.h"

namespace sherpa_onnx {

/** `<module>_PROVIDER_FAILED` when `execution_provider` is not cpu, else "". */
inline std::string ProviderFailedCode(const char* module, const std::string& execution_provider) {
  if (!IsAcceleratedProvider(execution_provider)) return "";
  return std::string(module) + "_PROVIDER_FAILED";
}

/** `<error> (execution provider <p>)`. */
inline std::string ProviderFailedMessage(const std::string& error,
                                         const std::string& execution_provider) {
  return error + " (execution provider " + execution_provider + ")";
}

/**
 * The text a pipeline worker fails with for a wrapper result: a provider failure
 * (`errorCode` `<MODULE>_PROVIDER_FAILED`) starts with its code, which the JS
 * completion turns back into the code and `userInfo.provider`; else `error`.
 */
inline std::string RunErrorText(const std::string& error_code, const std::string& error) {
  static const std::string kSuffix = "_PROVIDER_FAILED";
  if (error_code.size() > kSuffix.size() &&
      error_code.compare(error_code.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
    return error_code + ": " + error;
  }
  return error;
}

/** True for `<MODULE>_PROVIDER_FAILED: ...` (see RunEngine). */
inline bool IsProviderFailureMessage(const std::string& message) {
  return sherpaonnx::IsProviderFailureMessage(message);
}

/**
 * How a segment-based live pipeline treats the exception of a failed segment. Out of
 * memory (a typed std::bad_alloc, process allocation-failure text, or a coded failure with the
 * module's out-of-memory code) and a run that failed under a provider other than cpu
 * (`<MODULE>_PROVIDER_FAILED`, as a coded failure or the RunEngine text) are FATAL: the pipeline
 * stops at once and completes with that code, because later segments would fail the same way.
 * A coded failure (SoCodedError) keeps its code; the codes in `fatal_codes` (e.g.
 * TTS_LEXICON_MISSING) and a failure that names a buffer are fatal too. Any other failure is
 * recorded and the next segment still runs. `e` null is a non-std exception. Nothing here reads a
 * code out of message text except the shared provider-failure look (IsProviderFailureMessage).
 */
struct PipelineFailureKind {
  bool out_of_memory = false;
  bool provider_failed = false;
  /** The code of a coded failure (SoCodedError); empty when the failure has none. */
  std::string module_code;
  /** `module_code` is one of the module's fatal codes (every later segment would fail the same way). */
  bool module_code_fatal = false;
  /** The failure names a buffer (an output or input that went away). */
  bool names_buffer = false;
  bool fatal() const {
    return out_of_memory || provider_failed || module_code_fatal || names_buffer;
  }
};

inline PipelineFailureKind ClassifyPipelineFailure(const std::exception* e,
                                                   const std::string& out_of_memory_code,
                                                   const std::vector<std::string>& fatal_codes = {}) {
  PipelineFailureKind kind;
  if (const auto* coded = dynamic_cast<const SoCodedError*>(e)) {
    static const std::string kProviderSuffix = "_PROVIDER_FAILED";
    const std::string& code = coded->code();
    kind.module_code = code;
    kind.out_of_memory = !out_of_memory_code.empty() && code == out_of_memory_code;
    kind.provider_failed =
        !kind.out_of_memory && code.size() > kProviderSuffix.size() &&
        code.compare(code.size() - kProviderSuffix.size(), kProviderSuffix.size(),
                     kProviderSuffix) == 0;
    for (const auto& fatal : fatal_codes) {
      if (!code.empty() && code == fatal) kind.module_code_fatal = true;
    }
    kind.names_buffer = coded->bufferRole() != nullptr;
    return kind;
  }
  const std::string what = e != nullptr ? e->what() : "";
  kind.out_of_memory = e != nullptr && sherpaonnx::IsOutOfMemory(*e);
  kind.provider_failed = !kind.out_of_memory && IsProviderFailureMessage(what);
  return kind;
}

/**
 * Runs one engine call (decode, generate, ...). Under a provider other than cpu
 * a C++ exception from it is rethrown as
 * `<MODULE>_PROVIDER_FAILED: <error> (execution provider <p>)`; the bridges,
 * pipeline workers and JNI guards keep that code. On cpu, and for out of
 * memory (std::bad_alloc or an allocation-failure text, sherpaonnx::IsOutOfMemory),
 * the exception passes unchanged. Only the engine call goes in `fn`:
 * argument checks, missing instances and buffer errors keep their own codes.
 */
template <class F>
decltype(auto) RunEngine(const char* module, const std::string& execution_provider, F&& fn) {
  try {
    return std::forward<F>(fn)();
  } catch (const std::bad_alloc&) {
    throw;
  } catch (const std::exception& e) {
    const std::string code = ProviderFailedCode(module, execution_provider);
    if (code.empty() || IsProviderFailureMessage(e.what()) || sherpaonnx::IsOutOfMemory(e)) throw;
    throw std::runtime_error(code + ": " + ProviderFailedMessage(e.what(), execution_provider));
  }
}

}  // namespace sherpa_onnx
