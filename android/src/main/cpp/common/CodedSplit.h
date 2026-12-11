#pragma once

/**
 * The one parser of a flattened "CODE: message" text. Only for text that already arrives in
 * that form (an engine or third-party exception, an older inner API); new code passes
 * `SoError` / `SoCodedError` and never flattens. Kotlin, ObjC and TS do not parse error text.
 */

#include <cstddef>
#include <initializer_list>
#include <string>

/**
 * Splits `raw` into code and message when it is exactly `<PREFIX><[A-Z0-9_]+>: <message>`
 * with PREFIX one of `allowedPrefixes` (e.g. "TEXT_"): at least one code character follows
 * the prefix, the code ends at the first ':' and a single space follows it. The message is
 * everything after that space (it may be empty or span lines). Returns false, leaving the
 * outputs untouched, for anything else.
 */
bool so_coded_split(const std::string &raw, const char *const *allowedPrefixes,
                    size_t prefixCount, std::string *code, std::string *message);

inline bool so_coded_split(const std::string &raw,
                           std::initializer_list<const char *> allowedPrefixes, std::string *code,
                           std::string *message) {
  return so_coded_split(raw, allowedPrefixes.begin(), allowedPrefixes.size(), code, message);
}
