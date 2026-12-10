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
 * memory (a typed std::bad_alloc, process allocation-failure text, or the module's own
 * out-of-memory code at the start of the message) and a run that failed under a provider
 * other than cpu (`<MODULE>_PROVIDER_FAILED: ...`) are FATAL: the pipeline stops at once and
 * completes with that code, because later segments would fail the same way. Any other
 * failure is recorded and the next segment still runs. A message that starts with a module
 * code (`module_prefix`, e.g. `TTS_`) keeps that code, and the codes in `fatal_codes`
 * (e.g. TTS_LEXICON_MISSING) are fatal too. `e` null is a non-std exception.
 */
struct PipelineFailureKind {
  bool out_of_memory = false;
  bool provider_failed = false;
  /** The module code at the start of the message (`TTS_LEXICON_MISSING: ...`); empty when none. */
  std::string module_code;
  /** `module_code` is one of the module's fatal codes (every later segment would fail the same way). */
  bool module_code_fatal = false;
  bool fatal() const { return out_of_memory || provider_failed || module_code_fatal; }
};

/**
 * The module code a failure message starts with: `<prefix>[A-Z_]+` followed by ':'
 * (for example `TTS_LEXICON_MISSING: ...` with prefix `TTS_`). Empty when there is none.
 */
inline std::string ModuleCodeOfMessage(const std::string& what, const std::string& prefix) {
  if (prefix.empty() || what.rfind(prefix, 0) != 0) return "";
  size_t i = prefix.size();
  while (i < what.size() && ((what[i] >= 'A' && what[i] <= 'Z') || what[i] == '_')) ++i;
  if (i == prefix.size() || i >= what.size() || what[i] != ':') return "";
  return what.substr(0, i);
}

inline PipelineFailureKind ClassifyPipelineFailure(const std::exception* e,
                                                   const std::string& out_of_memory_code,
                                                   const std::string& module_prefix = "",
                                                   const std::vector<std::string>& fatal_codes = {}) {
  PipelineFailureKind kind;
  const std::string what = e != nullptr ? e->what() : "";
  kind.out_of_memory = (e != nullptr && sherpaonnx::IsOutOfMemory(*e)) ||
                       (!out_of_memory_code.empty() && what.rfind(out_of_memory_code, 0) == 0);
  kind.provider_failed = !kind.out_of_memory && IsProviderFailureMessage(what);
  if (!kind.out_of_memory && !kind.provider_failed) {
    kind.module_code = ModuleCodeOfMessage(what, module_prefix);
    for (const auto& code : fatal_codes) {
      if (!kind.module_code.empty() && kind.module_code == code) kind.module_code_fatal = true;
    }
  }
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
