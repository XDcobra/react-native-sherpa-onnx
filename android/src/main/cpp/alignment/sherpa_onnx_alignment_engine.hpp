/**
 * Shared alignment engine for proportional / estimated / accurate subtitle timing.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sherpa_onnx_ctc_alignment.hpp"

namespace sherpa_onnx {
namespace alignment {

struct SubtitleItem {
  std::string text;
  double start_s = 0.0;
  double end_s = 0.0;
};

struct AlignmentResult {
  std::vector<SubtitleItem> subtitles;
  std::string timing_mode;
};

struct ForcedCtcToken {
  std::string text;
  double start_ms = 0.0;
  double end_ms = 0.0;
};

struct ForcedCtcDiagnostics {
  double ctc_blank_ratio = 0.0;
  int32_t frames_processed = 0;
};

struct ForcedCtcResult {
  std::vector<ForcedCtcToken> tokens;
  int32_t consumed_token_count = 0;
  ForcedCtcDiagnostics diagnostics;
};

AlignmentResult AlignProportional(
    const std::string& text,
    int32_t total_samples,
    int32_t sample_rate,
    const std::string& granularity  // sentence | word
);

AlignmentResult AlignEstimated(
    const std::string& text,
    const std::vector<int32_t>& segment_sample_counts,
    int32_t sample_rate,
    const std::string& granularity  // sentence | word
);

/**
 * Creates the alignment model of one engine: reads the optional vocab.json at `vocab_path` ("" =
 * a sidecar next to the model, else the baked English defaults) and builds the session under the
 * provider attempt list `provider`. See ctc_alignment::CtcAlignmentSession::Create.
 */
std::shared_ptr<ctc_alignment::CtcAlignmentSession> CreateAlignmentSession(
    const std::string& model_path,
    const std::string& vocab_path,
    const std::string& provider,
    int32_t num_threads,
    ctc_alignment::ProviderInfo* provider_info = nullptr  // also filled on failure
);

/** Accurate alignment on one PCM slice with the engine's own session. */
AlignmentResult AlignAccurateFromPcm(
    ctc_alignment::CtcAlignmentSession& session,
    const std::string& text,
    const float* samples,
    size_t sample_count,
    int32_t sample_rate,
    const std::string& granularity  // sentence | word | character
);

ForcedCtcResult AlignAccurateForcedCtcFromPcm(
    ctc_alignment::CtcAlignmentSession& session,
    const std::string& window_text,
    const float* samples,
    size_t sample_count,
    int32_t sample_rate,
    const std::string& granularity,  // sentence | word
    const std::string& language = ""
);

}  // namespace alignment
}  // namespace sherpa_onnx
