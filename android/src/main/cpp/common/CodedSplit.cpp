#include "CodedSplit.h"

#include <cstring>
#include <utility>

namespace {

bool IsCodeChar(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

}  // namespace

bool so_coded_split(const std::string &raw, const char *const *allowedPrefixes,
                    size_t prefixCount, std::string *code, std::string *message) {
  const size_t colon = raw.find(':');
  if (colon == std::string::npos || colon + 1 >= raw.size() || raw[colon + 1] != ' ') {
    return false;
  }
  bool prefixed = false;
  for (size_t p = 0; p < prefixCount && !prefixed; ++p) {
    const char *prefix = allowedPrefixes[p];
    if (prefix == nullptr) continue;
    const size_t len = std::strlen(prefix);
    // At least one code character after the prefix.
    prefixed = len > 0 && colon > len && raw.compare(0, len, prefix) == 0;
  }
  if (!prefixed) return false;
  for (size_t i = 0; i < colon; ++i) {
    if (!IsCodeChar(raw[i])) return false;
  }
  if (code) *code = raw.substr(0, colon);
  if (message) *message = raw.substr(colon + 2);
  return true;
}

SoCodedError so_coded_error_of(const std::string &raw, const char *const *allowedPrefixes,
                               size_t prefixCount, const char *fallbackCode,
                               const char *fallbackMessage) {
  std::string code;
  std::string message;
  if (so_coded_split(raw, allowedPrefixes, prefixCount, &code, &message)) {
    return SoCodedError(std::move(code), message);
  }
  return SoCodedError(fallbackCode != nullptr ? fallbackCode : "",
                      raw.empty() && fallbackMessage != nullptr ? std::string(fallbackMessage) : raw);
}
