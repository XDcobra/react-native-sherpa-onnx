#pragma once

#include <cstdint>
#include <string>

namespace sherpa_onnx {

/** One tried attempt, as the JS `ProviderAttempt`. */
struct ProviderAttemptInfo {
  /** The entry as the caller passed it, including `:<file>`. */
  std::string provider;
  /**
   * The model the attempt built, for an engine made of several models (offline
   * diarization: `segmentation`, `embedding`); "" for an engine with one model.
   */
  std::string model;
  /** `created`, `unavailable`, `failed`. */
  std::string outcome;
  /** `unknown_provider`, `platform`, `not_compiled`, `runtime_missing`, `os_version`, `options_rejected`, `model_mismatch`, `create_failed`, `out_of_memory`; "" when created. */
  std::string reason;
  /** One line, at most kMaxProviderMessage bytes; "" when none. */
  std::string message;
  int64_t duration_ms = 0;
};

}  // namespace sherpa_onnx
