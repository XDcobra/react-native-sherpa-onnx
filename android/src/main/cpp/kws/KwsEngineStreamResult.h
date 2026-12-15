#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sherpaonnx {

struct KwsEngineStreamResult {
  std::string keyword;
  std::vector<std::string> tokens;
  /** Token start times and the keyword start in µs (sherpa's float seconds, rounded here). */
  std::vector<int64_t> timestampsUs;
  int64_t startUs = 0;
};

}  // namespace sherpaonnx
