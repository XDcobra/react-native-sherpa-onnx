/**
 * SoInitOptionTable.h
 *
 * Table-driven init scalars: a new option of a feature is one row. A row names the public TS key,
 * the engine config field it writes (straight into the config, no settings copy) and its default;
 * the rule of the row's kind reads the value through OptionReader (OptionMap.h), so every
 * message comes from the one rule layer. Header-only.
 *
 * Rules (the same for every feature):
 * - an option the caller did not set (absent) takes the row default;
 * - a value of the wrong type, not finite, not whole (whole rows) or negative (non-negative
 *   rows) is kInvalidOption naming the key;
 * - kCount (a count, rate or size): a whole value below the row minimum takes the default
 *   (`numThreads: 0` is "the default", as in the inits not migrated yet);
 * - kPositiveWhole: a whole value >= 1 or absent; a set value below 1 is kInvalidOption naming the
 *   key (the value 0 is not "the default": the row default is what an absent option means, e.g.
 *   the alignment numThreads 0 = ONNX Runtime's own choice);
 * - kFloat: any finite value the float can hold, negative ones included (a score);
 * - kRangedFloat: a finite value inside the row range (the lower bound may be exclusive); a value
 *   outside is kInvalidOption naming the key ("option 'x' is out of range"), never clamped;
 * - kSecondsFromMs: a time that crosses in milliseconds and is stored in seconds (converted
 *   once, here); a negative value, and 0 when the row has no "off" (`zeroIsUnset`), takes the default;
 * - kText: trimmed; blank takes the default.
 *
 * A default that depends on the chosen model (the window of a VAD model kind) is a function of
 * the feature's context (`Ctx`): ReadInitRows leaves such a field to ApplyDeferredDefaults, which
 * the feature calls once the model is known. So the rows run before any model I/O (an invalid
 * option fails fast) and no field needs a "0 = unset" sentinel.
 */

#ifndef SHERPA_ONNX_SO_INIT_OPTION_TABLE_H
#define SHERPA_ONNX_SO_INIT_OPTION_TABLE_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitScalars.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {

enum class SoInitRowKind {
  kCount,             // whole int32; below `minimum` -> default
  kPositiveWhole,     // whole int32 >= 1; a set value below 1 is invalid, absent -> default
  kNonNegativeWhole,  // whole int32 >= 0 (durations in ms)
  kNonNegativeFloat,  // finite float >= 0 (thresholds)
  kFloat,             // finite float, negative values kept (scores)
  kRangedFloat,       // finite float inside [min, max] (min exclusive on request); outside is out of range
  kSecondsFromMs,     // ms in, seconds out; negative (and 0 with zeroIsUnset) -> default, or invalid with negativeIsInvalid
  kBool,
  kText,              // trimmed; blank -> default
};

template <class Config, class Ctx>
struct SoInitRow {
  SoInitRowKind kind;
  const char* key;
  int32_t Config::* i32;
  float Config::* f32;
  bool Config::* b;
  std::string Config::* str;
  int32_t minimum;
  int32_t defaultInt;
  float defaultFloat;
  bool defaultBool;
  const char* defaultText;
  /** kSecondsFromMs: a value of 0 ms takes the default (the engine has no "off" for it). */
  bool zeroIsUnset;
  /** kSecondsFromMs: a negative value is an invalid option (not the default). */
  bool negativeIsInvalid;
  /** Set: the default depends on the context (ApplyDeferredDefaults); kCount rows only. */
  int32_t (*defaultIntOf)(const Ctx&);
  /** kRangedFloat: the accepted range; `minExclusive` makes the lower bound itself invalid. */
  float rangeMin;
  float rangeMax;
  bool minExclusive;
};

/** The row factories of a feature (Config = its engine config, Ctx = what a deferred default reads). */
template <class Config, class Ctx>
struct SoInitRows {
  using Row = SoInitRow<Config, Ctx>;

  static constexpr Row Count(const char* key, int32_t Config::* field, int32_t minimum, int32_t dflt) {
    Row r{};
    r.kind = SoInitRowKind::kCount;
    r.key = key;
    r.i32 = field;
    r.minimum = minimum;
    r.defaultInt = dflt;
    return r;
  }
  static constexpr Row CountOf(const char* key, int32_t Config::* field, int32_t minimum,
                               int32_t (*dfltOf)(const Ctx&)) {
    Row r = Count(key, field, minimum, 0);
    r.defaultIntOf = dfltOf;
    return r;
  }
  /** A whole number >= 1 when set (0 and negatives are invalid); `dflt` is what an absent option means. */
  static constexpr Row PositiveWhole(const char* key, int32_t Config::* field, int32_t dflt) {
    Row r{};
    r.kind = SoInitRowKind::kPositiveWhole;
    r.key = key;
    r.i32 = field;
    r.defaultInt = dflt;
    return r;
  }
  static constexpr Row NonNegativeWhole(const char* key, int32_t Config::* field, int32_t dflt) {
    Row r{};
    r.kind = SoInitRowKind::kNonNegativeWhole;
    r.key = key;
    r.i32 = field;
    r.defaultInt = dflt;
    return r;
  }
  static constexpr Row NonNegativeFloat(const char* key, float Config::* field, float dflt) {
    Row r{};
    r.kind = SoInitRowKind::kNonNegativeFloat;
    r.key = key;
    r.f32 = field;
    r.defaultFloat = dflt;
    return r;
  }
  static constexpr Row Float(const char* key, float Config::* field, float dflt) {
    Row r{};
    r.kind = SoInitRowKind::kFloat;
    r.key = key;
    r.f32 = field;
    r.defaultFloat = dflt;
    return r;
  }
  /** A float inside [min, max] (or (min, max] with `minExclusive`); the default is used when unset. */
  static constexpr Row RangedFloat(const char* key, float Config::* field, float dflt, float min, float max,
                                   bool minExclusive = false) {
    Row r{};
    r.kind = SoInitRowKind::kRangedFloat;
    r.key = key;
    r.f32 = field;
    r.defaultFloat = dflt;
    r.rangeMin = min;
    r.rangeMax = max;
    r.minExclusive = minExclusive;
    return r;
  }
  static constexpr Row SecondsFromMs(const char* key, float Config::* field, float defaultSeconds,
                                     bool zeroIsUnset) {
    Row r{};
    r.kind = SoInitRowKind::kSecondsFromMs;
    r.key = key;
    r.f32 = field;
    r.defaultFloat = defaultSeconds;
    r.zeroIsUnset = zeroIsUnset;
    return r;
  }
  /** A duration in ms (stored in seconds): unset takes the default, a negative value is an invalid option. */
  static constexpr Row NonNegativeSecondsFromMs(const char* key, float Config::* field, float defaultSeconds) {
    Row r = SecondsFromMs(key, field, defaultSeconds, /*zeroIsUnset=*/false);
    r.negativeIsInvalid = true;
    return r;
  }
  static constexpr Row Bool(const char* key, bool Config::* field, bool dflt) {
    Row r{};
    r.kind = SoInitRowKind::kBool;
    r.key = key;
    r.b = field;
    r.defaultBool = dflt;
    return r;
  }
  static constexpr Row Text(const char* key, std::string Config::* field, const char* dflt) {
    Row r{};
    r.kind = SoInitRowKind::kText;
    r.key = key;
    r.str = field;
    r.defaultText = dflt;
    return r;
  }

  // The rows every engine shares (same key, same rule).
  static constexpr Row NumThreads(int32_t Config::* field, int32_t dflt) {
    return Count("numThreads", field, 1, dflt);
  }
  static constexpr Row Provider(std::string Config::* field, const char* dflt) {
    return Text("provider", field, dflt);
  }
  static constexpr Row Debug(bool Config::* field, bool dflt) { return Bool("debug", field, dflt); }
};

/** Bit i set: rows[i] waits for ApplyDeferredDefaults. */
using SoInitDeferred = uint64_t;

/**
 * Reads every row from `options` into `*config` (the set values and the constant defaults).
 * Returns kInvalidOption naming the key of the first invalid value; `*deferred` gets the rows
 * whose default waits for the context. Keys no row names are ignored.
 */
template <class Config, class Ctx, size_t N>
SoInitError ReadInitRows(const SoInitRow<Config, Ctx> (&rows)[N], const OptionMap& options, Config* config,
                         SoInitDeferred* deferred) {
  static_assert(N <= 64, "SoInitDeferred holds 64 rows");
  OptionReader r(options);
  SoInitDeferred later = 0;
  for (size_t i = 0; i < N; ++i) {
    const SoInitRow<Config, Ctx>& row = rows[i];
    switch (row.kind) {
      case SoInitRowKind::kCount: {
        const std::optional<int32_t> v = r.int32(row.key);
        if (v.has_value() && *v >= row.minimum) {
          config->*row.i32 = *v;
        } else if (row.defaultIntOf != nullptr) {
          later |= SoInitDeferred{1} << i;
        } else {
          config->*row.i32 = row.defaultInt;
        }
        break;
      }
      case SoInitRowKind::kPositiveWhole: {
        const std::optional<int32_t> v = r.int32(row.key);
        if (v.has_value() && *v < 1) {
          return SoInitError::Invalid(row.key, option_rule::NotPositive(row.key));
        }
        config->*row.i32 = v.value_or(row.defaultInt);
        break;
      }
      case SoInitRowKind::kNonNegativeWhole:
        config->*row.i32 = r.int32(row.key, /*nonNegative=*/true).value_or(row.defaultInt);
        break;
      case SoInitRowKind::kNonNegativeFloat:
        config->*row.f32 = r.float32(row.key, /*nonNegative=*/true).value_or(row.defaultFloat);
        break;
      case SoInitRowKind::kFloat:
        config->*row.f32 = r.float32(row.key).value_or(row.defaultFloat);
        break;
      case SoInitRowKind::kRangedFloat: {
        const std::optional<float> v = r.float32(row.key);
        if (v.has_value()) {
          if (*v < row.rangeMin || *v > row.rangeMax || (row.minExclusive && *v == row.rangeMin)) {
            return SoInitError::Invalid(row.key, option_rule::OutOfRange(row.key));
          }
          config->*row.f32 = *v;
        } else {
          config->*row.f32 = row.defaultFloat;
        }
        break;
      }
      case SoInitRowKind::kSecondsFromMs: {
        std::string message;
        if (!so_init::SecondsOr(row.key, r.num(row.key), row.defaultFloat, row.zeroIsUnset, &(config->*row.f32),
                                &message, row.negativeIsInvalid)) {
          return SoInitError::Invalid(row.key, message);
        }
        break;
      }
      case SoInitRowKind::kBool:
        config->*row.b = r.boolean(row.key).value_or(row.defaultBool);
        break;
      case SoInitRowKind::kText:
        config->*row.str = so_init::TextOr(r.str(row.key), row.defaultText);
        break;
    }
    if (!r.ok()) return SoInitError::Invalid(r.errorKey(), r.error());
  }
  *deferred = later;
  return {};
}

/** Fills the deferred rows from the context (the chosen model). */
template <class Config, class Ctx, size_t N>
void ApplyDeferredDefaults(const SoInitRow<Config, Ctx> (&rows)[N], SoInitDeferred deferred, const Ctx& ctx,
                           Config* config) {
  for (size_t i = 0; i < N; ++i) {
    if ((deferred >> i) & 1u) config->*rows[i].i32 = rows[i].defaultIntOf(ctx);
  }
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_OPTION_TABLE_H
