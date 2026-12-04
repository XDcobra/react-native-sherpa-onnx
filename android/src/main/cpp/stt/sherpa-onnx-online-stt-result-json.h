#pragma once

#include <cstdlib>
#include <string>

namespace sherpaonnx {

/**
 * Reads `start_time` (seconds) from OnlineRecognizerResult::json.
 *
 * sherpa-onnx's C/C++ API has no `start_time` field on the streaming result;
 * the value (upstream OnlineRecognizerResult::start_time: the stream position
 * of the first frame of the current segment, counted from the first sample fed
 * and surviving Reset) only comes out in the result's JSON. The key is searched
 * from the end: `text` and `tokens` are quoted strings that cannot contain an
 * unescaped `"start_time":`, and the two fields after it hold no strings.
 *
 * @return false when the key is missing or not followed by a number.
 */
inline bool ParseOnlineResultStartTimeSeconds(const std::string& json,
                                              double* seconds) {
  static const std::string kKey = "\"start_time\":";
  const size_t at = json.rfind(kKey);
  if (at == std::string::npos) return false;
  const char* begin = json.c_str() + at + kKey.size();
  char* end = nullptr;
  const double value = std::strtod(begin, &end);
  if (end == begin) return false;
  if (seconds != nullptr) *seconds = value;
  return true;
}

}  // namespace sherpaonnx
