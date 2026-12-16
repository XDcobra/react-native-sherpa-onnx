#pragma once

#include "../common/TimeConv.h"

#include <algorithm>
#include <cmath>
#include <vector>

struct PaUsRange {
  double fromUs = 0;
  double toUs = 0;
};

struct PaFrameSpan {
  int64_t startFrame = 0;
  int64_t endFrame = 0;
  int64_t length() const { return std::max<int64_t>(0, endFrame - startFrame); }
};

inline bool pa_validSaveRange(PaUsRange range) {
  return std::isfinite(range.fromUs) && std::isfinite(range.toUs) && range.toUs > range.fromUs;
}

// Callers validate the ranges at the bridge before normalizing them.
inline std::vector<PaUsRange> pa_normalizeUsRanges(std::vector<PaUsRange> ranges) {
  std::sort(ranges.begin(), ranges.end(), [](const PaUsRange &a, const PaUsRange &b) {
    if (a.fromUs != b.fromUs) return a.fromUs < b.fromUs;
    return a.toUs < b.toUs;
  });
  std::vector<PaUsRange> merged;
  merged.reserve(ranges.size());
  for (const auto &r : ranges) {
    if (merged.empty() || r.fromUs > merged.back().toUs) {
      merged.push_back(r);
    } else if (r.toUs > merged.back().toUs) {
      merged.back().toUs = r.toUs;
    }
  }
  return merged;
}

inline std::vector<PaFrameSpan> pa_toFrameSpans(
    const std::vector<PaUsRange> &normalized, int sampleRate, int64_t totalFrames) {
  std::vector<PaFrameSpan> spans;
  if (normalized.empty() || sampleRate <= 0 || totalFrames <= 0) return spans;
  spans.reserve(normalized.size());
  for (const auto &range : normalized) {
    const auto start = std::min(so::UsToFrames(range.fromUs, sampleRate), totalFrames);
    const auto end = std::min(so::UsToFrames(range.toUs, sampleRate), totalFrames);
    if (end <= start) continue;
    // A gap in µs can disappear after conversion to whole frames.
    if (spans.empty() || start > spans.back().endFrame) {
      spans.push_back({start, end});
    } else {
      spans.back().endFrame = std::max(spans.back().endFrame, end);
    }
  }
  return spans;
}

inline int64_t pa_totalSaveFrames(const std::vector<PaFrameSpan> &spans) {
  int64_t total = 0;
  for (const auto &span : spans) total += span.length();
  return total;
}
