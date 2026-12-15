// Host tests of the shared offline STT setConfig resolve (ResolveSttSetConfig): the fields that
// change after init (decodingMethod, maxActivePaths, hotwordsFile, hotwordsScore, blankPenalty,
// ruleFsts, ruleFars) follow the same scalar rules as the init rows, on both platforms.
#include "OptionMap.h"
#include "sherpa-onnx-stt-init.h"

#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <vector>

using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveSttSetConfig;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::SttRuntimeConfigOptions;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
OptionMap Opts(std::initializer_list<std::pair<const char*, OptionValue>> items) {
  OptionMap m;
  for (const auto& kv : items) m[kv.first] = kv.second;
  return m;
}
OptionValue S(const char* v) { return OptionValue::String(v); }
OptionValue N(double v) { return OptionValue::Number(v); }
}  // namespace

TEST(SttSetConfigResolve, NothingSetChangesNothing) {
  SttRuntimeConfigOptions o;
  ASSERT_FALSE(ResolveSttSetConfig({}, &o).failed());
  EXPECT_FALSE(o.decoding_method.has_value());
  EXPECT_FALSE(o.max_active_paths.has_value());
  EXPECT_FALSE(o.hotwords_file.has_value());
  EXPECT_FALSE(o.hotwords_score.has_value());
  EXPECT_FALSE(o.blank_penalty.has_value());
  EXPECT_FALSE(o.rule_fsts.has_value());
  EXPECT_FALSE(o.rule_fars.has_value());
}

TEST(SttSetConfigResolve, SetValues) {
  SttRuntimeConfigOptions o;
  ASSERT_FALSE(ResolveSttSetConfig(Opts({{"decodingMethod", S(" modified_beam_search ")},
                                         {"maxActivePaths", N(8)},
                                         {"hotwordsFile", S(" /h.txt ")},
                                         {"hotwordsScore", N(3.5)},
                                         {"blankPenalty", N(0.25)},
                                         {"ruleFsts", S("/a.fst")},
                                         {"ruleFars", S("/b.far")}}),
                                   &o)
                   .failed());
  EXPECT_EQ(o.decoding_method, std::optional<std::string>("modified_beam_search"));
  EXPECT_EQ(o.max_active_paths, std::optional<int32_t>(8));
  EXPECT_EQ(o.hotwords_file, std::optional<std::string>("/h.txt"));
  EXPECT_EQ(o.hotwords_score, std::optional<float>(3.5f));
  EXPECT_EQ(o.blank_penalty, std::optional<float>(0.25f));
  EXPECT_EQ(o.rule_fsts, std::optional<std::string>("/a.fst"));
  EXPECT_EQ(o.rule_fars, std::optional<std::string>("/b.far"));
}

TEST(SttSetConfigResolve, NegativeScoresPassThroughOnBothPlatforms) {
  SttRuntimeConfigOptions o;
  ASSERT_FALSE(ResolveSttSetConfig(Opts({{"hotwordsScore", N(-2.5)}, {"blankPenalty", N(-0.5)}}), &o).failed());
  EXPECT_EQ(o.hotwords_score, std::optional<float>(-2.5f));
  EXPECT_EQ(o.blank_penalty, std::optional<float>(-0.5f));
  ASSERT_FALSE(ResolveSttSetConfig(Opts({{"blankPenalty", N(0)}, {"hotwordsScore", N(0)}}), &o).failed());
  EXPECT_EQ(o.blank_penalty, std::optional<float>(0.f));  // zero is a value, not "unset"
  EXPECT_EQ(o.hotwords_score, std::optional<float>(0.f));
}

TEST(SttSetConfigResolve, MaxActivePathsBelowOneIsNotApplied) {
  for (double v : {0.0, -1.0}) {
    SttRuntimeConfigOptions o;
    ASSERT_FALSE(ResolveSttSetConfig(Opts({{"maxActivePaths", N(v)}}), &o).failed()) << v;
    EXPECT_FALSE(o.max_active_paths.has_value()) << v;
  }
}

TEST(SttSetConfigResolve, EmptyPathsClearAndBlankDecodingMethodIsUnset) {
  SttRuntimeConfigOptions o;
  ASSERT_FALSE(ResolveSttSetConfig(Opts({{"hotwordsFile", S("")}, {"ruleFsts", S("  ")}, {"ruleFars", S("")},
                                         {"decodingMethod", S(" ")}}),
                                   &o)
                   .failed());
  EXPECT_EQ(o.hotwords_file, std::optional<std::string>(""));  // clears the hotwords
  EXPECT_EQ(o.rule_fsts, std::optional<std::string>(""));
  EXPECT_EQ(o.rule_fars, std::optional<std::string>(""));
  EXPECT_FALSE(o.decoding_method.has_value());
}

TEST(SttSetConfigResolve, InvalidValuesNameTheKey) {
  struct Row {
    OptionMap options;
    const char* key;
    const char* message;
  };
  const std::vector<Row> rows = {
      {Opts({{"maxActivePaths", N(1.5)}}), "maxActivePaths", "option 'maxActivePaths' must be a whole number in the 32-bit range"},
      {Opts({{"hotwordsScore", N(kNaN)}}), "hotwordsScore", "option 'hotwordsScore' must be a finite number"},
      {Opts({{"blankPenalty", N(1e39)}}), "blankPenalty", "option 'blankPenalty' is outside the float range"},
      {Opts({{"decodingMethod", N(1)}}), "decodingMethod", "option 'decodingMethod' must be a string"},
      {Opts({{"hotwordsFile", OptionValue::Bool(true)}}), "hotwordsFile", "option 'hotwordsFile' must be a string"},
      {Opts({{"ruleFars", OptionValue::Unsupported()}}), "ruleFars", "option 'ruleFars' has an unsupported value type"},
  };
  for (const Row& r : rows) {
    SttRuntimeConfigOptions o;
    const SoInitError e = ResolveSttSetConfig(r.options, &o);
    ASSERT_TRUE(e.failed()) << r.key;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << r.key;
    EXPECT_EQ(e.key, r.key);
    EXPECT_EQ(e.message, r.message);
  }
}
