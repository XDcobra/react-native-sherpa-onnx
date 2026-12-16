#pragma once

#include "AudioRegistry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

// Both bridges pass the wire options here before creating the live entry.
inline const char *ResolveLiveRetention(const std::string &mode, const std::string &path,
                                       double maxMs, const std::string &trim, double trimMaxMs,
                                       bool sdkOwnedPath, const std::string &tempDir,
                                       PaLiveSpoolOptions *spool) {
  *spool = {};
  if (mode == "none") return nullptr;

  const auto capSeconds = [](double ms) {
    if (!std::isfinite(ms) || ms <= 0) return 0.0;
    return std::max(ms / 1000.0, std::numeric_limits<double>::min());
  };
  if (mode == "path") {
    if (path.empty()) return "retention.mode 'path' requires a retentionPath";
    if (trim == "maxDuration") {
      spool->maxSeconds = capSeconds(trimMaxMs);
      if (spool->maxSeconds == 0) {
        return "retention.trim.maxMs must be a finite number > 0";
      }
    } else if (!trim.empty() && trim != "auto" && trim != "session") {
      return "retention.trim must be 'auto', 'session', or {maxMs}";
    }
  } else if (mode == "maxDuration") {
    spool->maxSeconds = capSeconds(maxMs);
    if (spool->maxSeconds == 0) {
      return "retention.mode 'maxDuration' requires a finite maxMs > 0";
    }
  } else if (mode != "auto" && mode != "session") {
    return "Unknown retentionMode";
  }

  if (path.empty()) {
    if (tempDir.empty()) return "A temporary spool requires a cache directory";
    spool->path = tempDir + (tempDir.back() == '/' ? "" : "/") +
                  pa_generate_id("live_spool") + ".wav";
    spool->temporary = true;
  } else {
    spool->path = path;
    spool->temporary = mode == "path" && sdkOwnedPath;
  }
  return nullptr;
}
