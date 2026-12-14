/**
 * SoInitOptionTable.h
 *
 * Table-driven init scalars: a new option of a feature is one row, not a field in a Parse
 * function plus a line in a Resolve function. A row names the TS key, the request field (what the
 * caller set; nullopt = unset), the settings field (what the engine gets) and the default; the
 * rule of the row's kind lives in SoInitScalars.h. ParseInitRows reads the request from an
 * OptionMap (wrong type = an error naming the key), ResolveInitRows applies the defaults and the
 * range rules. Rules that need more than one field (aliases, a default per model type) stay
 * as a short step in the feature's own Resolve. Header-only.
 */

#ifndef SHERPA_ONNX_SO_INIT_OPTION_TABLE_H
#define SHERPA_ONNX_SO_INIT_OPTION_TABLE_H

#include "OptionMap.h"
#include "init/SoInitScalars.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {

enum class InitOptKind {
  kWhole,              // whole int32; below `minimum` -> default
  kFloat,              // float, negative kept
  kNonNegFloat,        // float; negative -> default
  kClampedNonNegFloat, // float; negative -> 0
  kSecondsToMs,        // seconds -> whole ms (llround once); negative -> default
  kBool,
  kText,               // trimmed; blank -> default
};

template <class Q, class S>
struct InitOptRow {
  InitOptKind kind;
  const char* key;
  std::optional<double> Q::* num = nullptr;
  std::optional<bool> Q::* flag = nullptr;
  std::optional<std::string> Q::* text = nullptr;
  int32_t S::* i32 = nullptr;
  float S::* f32 = nullptr;
  bool S::* b = nullptr;
  std::string S::* str = nullptr;
  int32_t minimum = 0;
  int32_t defaultInt = 0;
  float defaultFloat = 0.f;
  bool defaultBool = false;
  const char* defaultText = "";
};

template <class Q, class S>
InitOptRow<Q, S> WholeRow(const char* key, std::optional<double> Q::* q, int32_t S::* s, int32_t minimum,
                          int32_t dflt) {
  InitOptRow<Q, S> r{InitOptKind::kWhole, key};
  r.num = q;
  r.i32 = s;
  r.minimum = minimum;
  r.defaultInt = dflt;
  return r;
}

template <class Q, class S>
InitOptRow<Q, S> FloatRow(InitOptKind kind, const char* key, std::optional<double> Q::* q, float S::* s,
                          float dflt) {
  InitOptRow<Q, S> r{kind, key};
  r.num = q;
  r.f32 = s;
  r.defaultFloat = dflt;
  return r;
}

template <class Q, class S>
InitOptRow<Q, S> SecondsToMsRow(const char* key, std::optional<double> Q::* q, int32_t S::* s,
                                int32_t defaultMs) {
  InitOptRow<Q, S> r{InitOptKind::kSecondsToMs, key};
  r.num = q;
  r.i32 = s;
  r.defaultInt = defaultMs;
  return r;
}

template <class Q, class S>
InitOptRow<Q, S> BoolRow(const char* key, std::optional<bool> Q::* q, bool S::* s, bool dflt) {
  InitOptRow<Q, S> r{InitOptKind::kBool, key};
  r.flag = q;
  r.b = s;
  r.defaultBool = dflt;
  return r;
}

template <class Q, class S>
InitOptRow<Q, S> TextRow(const char* key, std::optional<std::string> Q::* q, std::string S::* s,
                         const char* dflt) {
  InitOptRow<Q, S> r{InitOptKind::kText, key};
  r.text = q;
  r.str = s;
  r.defaultText = dflt;
  return r;
}

/** Reads every row's key from `reader` into `*q`; the caller checks reader.ok() once. */
template <class Q, class S, size_t N>
void ParseInitRows(const InitOptRow<Q, S> (&rows)[N], OptionReader& reader, Q* q) {
  for (const auto& row : rows) {
    if (row.num) q->*row.num = reader.num(row.key);
    else if (row.flag) q->*row.flag = reader.boolean(row.key);
    else if (row.text) q->*row.text = reader.str(row.key);
  }
}

/** Applies the defaults and range rules of every row; false with `*error` set on the first error. */
template <class Q, class S, size_t N>
bool ResolveInitRows(const InitOptRow<Q, S> (&rows)[N], const Q& q, S* s, std::string* error) {
  for (const auto& row : rows) {
    switch (row.kind) {
      case InitOptKind::kWhole:
        if (!so_init::WholeOr(row.key, q.*row.num, row.minimum, row.defaultInt, &(s->*row.i32), error)) return false;
        break;
      case InitOptKind::kFloat:
        if (!so_init::FloatOr(row.key, q.*row.num, row.defaultFloat, &(s->*row.f32), error)) return false;
        break;
      case InitOptKind::kNonNegFloat:
        if (!so_init::NonNegativeFloatOr(row.key, q.*row.num, row.defaultFloat, &(s->*row.f32), error)) return false;
        break;
      case InitOptKind::kClampedNonNegFloat:
        if (!so_init::ClampedNonNegativeFloatOr(row.key, q.*row.num, row.defaultFloat, &(s->*row.f32), error)) {
          return false;
        }
        break;
      case InitOptKind::kSecondsToMs:
        if (!so_init::SecondsToMsOr(row.key, q.*row.num, row.defaultInt, &(s->*row.i32), error)) return false;
        break;
      case InitOptKind::kBool:
        s->*row.b = (q.*row.flag).value_or(row.defaultBool);
        break;
      case InitOptKind::kText:
        s->*row.str = so_init::TextOr(q.*row.text, row.defaultText);
        break;
    }
  }
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_OPTION_TABLE_H
