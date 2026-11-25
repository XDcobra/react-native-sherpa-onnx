#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * A media time (µs) as the millisecond JSON number of the preview's results,
 * events and snapshot, the same on Android and iOS: whole milliseconds plus up
 * to three decimals, so the microseconds survive (1533.318, 1500, -0.5).
 */
inline std::string MsJson(int64_t us) {
  const bool negative = us < 0;
  const uint64_t a = negative ? static_cast<uint64_t>(-(us + 1)) + 1
                              : static_cast<uint64_t>(us);
  std::string s = negative ? "-" : "";
  s += std::to_string(a / 1000);
  const unsigned frac = static_cast<unsigned>(a % 1000);
  if (frac != 0) {
    char buf[8];
    std::snprintf(buf, sizeof buf, ".%03u", frac);
    std::string f(buf);
    while (f.back() == '0') f.pop_back();
    s += f;
  }
  return s;
}

/** The same time as a number (µs / 1000, exact to the microsecond). */
inline double MsValue(int64_t us) { return static_cast<double>(us) / 1000.0; }

/** A millisecond time from JS as µs, rounded once (1533.333 ms is 1533333 µs). */
inline int64_t UsFromMs(double ms) {
  if (!std::isfinite(ms)) return 0;
  return static_cast<int64_t>(std::llround(ms * 1000.0));
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
