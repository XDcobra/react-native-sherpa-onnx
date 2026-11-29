/**
 * Run failures after init under an execution provider other than cpu
 * (CoreML, NNAPI, XNNPACK, ...) reject with `<MODULE>_PROVIDER_FAILED`; the
 * provider goes into the message and into the rejection's details
 * (`userInfo.provider`), so the app can re-create the engine on cpu.
 */
#pragma once

#include <string>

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

}  // namespace sherpa_onnx
