#pragma once

/**
 * The one parser of a live buffer's spooling mode (text and segment buffers, both platforms):
 * `off`, `auto` or `on`, in any case and with surrounding blanks; empty means `on`. Anything else
 * is refused, and the create rejects with `<FAMILY>_INVALID_ARGUMENT`.
 */

#include <cctype>
#include <cstdint>
#include <string>

enum class SoSpoolMode : uint8_t { Off, Auto, On };

inline bool so_parse_spool_mode(const std::string &raw, SoSpoolMode *out) {
  size_t begin = 0;
  size_t end = raw.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin])) != 0) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1])) != 0) --end;
  std::string mode;
  mode.reserve(end - begin);
  for (size_t i = begin; i < end; ++i) {
    mode += static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i])));
  }
  SoSpoolMode parsed;
  if (mode == "off") {
    parsed = SoSpoolMode::Off;
  } else if (mode == "auto") {
    parsed = SoSpoolMode::Auto;
  } else if (mode == "on" || mode.empty()) {
    parsed = SoSpoolMode::On;
  } else {
    return false;
  }
  if (out != nullptr) *out = parsed;
  return true;
}
