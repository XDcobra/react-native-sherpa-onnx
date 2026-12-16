#include "alignment-options.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sherpaonnx::alignment {
namespace {

std::string NormalizeKeyword(std::string_view value) {
  constexpr std::string_view whitespace = " \t\n\r\f\v";
  const auto first = value.find_first_not_of(whitespace);
  if (first == std::string_view::npos) return {};
  std::string result(value.substr(first, value.find_last_not_of(whitespace) - first + 1));
  for (char& c : result) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  return result;
}

}  // namespace

int32_t SanitizeSampleCount(double value) {
  if (!std::isfinite(value) || value <= 0) return 0;
  return static_cast<int32_t>(
      std::min(value, static_cast<double>(std::numeric_limits<int32_t>::max())));
}

int32_t ValidatePcmSlice(std::string_view bufferId, double start, double count) {
  if (bufferId.empty()) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE", "pcm.audioBufferId is required.");
  }
  constexpr auto max = std::numeric_limits<int32_t>::max();
  if (!std::isfinite(start) || !std::isfinite(count)) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                       "pcm.startSample and pcm.sampleCount must be finite numbers.");
  }
  if (std::trunc(start) != start || std::trunc(count) != count) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                       "pcm.startSample and pcm.sampleCount must be integers.");
  }
  if (start < 0 || count <= 0 || start + count > max) {
    throw SoCodedError("ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                       "pcm slice must be within offline buffer bounds.");
  }
  return static_cast<int32_t>(start + count);
}

std::string NormalizeAlignmentMode(std::string_view mode) {
  std::string normalized = NormalizeKeyword(mode);
  if (normalized == "proportional" || normalized == "estimated" ||
      normalized == "accurate" || normalized == "vad") {
    return normalized;
  }
  throw std::invalid_argument("Unsupported alignment mode");
}

bool IsNormalizedAlignmentGranularity(std::string_view granularity) {
  return granularity == "sentence" || granularity == "word" || granularity == "character";
}

std::string NormalizeAlignmentGranularity(std::string_view granularity) {
  std::string normalized = NormalizeKeyword(granularity);
  if (normalized.empty()) return "sentence";
  if (IsNormalizedAlignmentGranularity(normalized)) return normalized;
  throw std::invalid_argument("Unsupported alignment granularity");
}

}  // namespace sherpaonnx::alignment
