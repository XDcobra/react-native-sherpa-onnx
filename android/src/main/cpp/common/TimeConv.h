#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace so {

inline constexpr int64_t kMicrosPerSecond = 1000000;

// Frame counts and positions are nonnegative. Floor and saturate to int64_t.
inline int64_t FramesToUs(int64_t frames, int sampleRate) {
  if (sampleRate <= 0 || frames <= 0) return 0;
  constexpr auto max = std::numeric_limits<int64_t>::max();
  if (frames <= max / kMicrosPerSecond) {
    return frames * kMicrosPerSecond / sampleRate;
  }
  const auto seconds = frames / sampleRate;
  const auto micros = frames % sampleRate * kMicrosPerSecond / sampleRate;
  return seconds > (max - micros) / kMicrosPerSecond
             ? max : seconds * kMicrosPerSecond + micros;
}

// Recover a frame from its floored µs timestamp. The epsilon absorbs roundoff at a frame edge.
inline int64_t UsToFrames(double us, int sampleRate) {
  if (!std::isfinite(us) || us <= 0 || sampleRate <= 0) return 0;
  const double frames = std::ceil(us * sampleRate / kMicrosPerSecond - 1e-9);
  constexpr auto max = std::numeric_limits<int64_t>::max();
  return frames >= static_cast<double>(max) ? max : static_cast<int64_t>(frames);
}

}  // namespace so
