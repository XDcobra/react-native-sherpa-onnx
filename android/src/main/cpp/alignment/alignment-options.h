#pragma once

#include "SoError.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace sherpaonnx::alignment {

int32_t SanitizeSampleCount(double value);
int32_t ValidatePcmSlice(std::string_view bufferId, double start, double count);
std::string NormalizeAlignmentMode(std::string_view mode);
std::string NormalizeAlignmentGranularity(std::string_view granularity);
bool IsNormalizedAlignmentGranularity(std::string_view granularity);

inline constexpr const char* kMissingSegmentSampleCounts =
    "Provide options.segmentSampleCounts (or options.chunks.segmentSampleCounts) for estimated mode.";

}  // namespace sherpaonnx::alignment
