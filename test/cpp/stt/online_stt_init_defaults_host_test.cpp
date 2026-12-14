#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "KwsInitDefaults.h"
#include "OnlineSttInitDefaults.h"

namespace {

using sherpaonnx::OnlineSttInitRequest;
using sherpaonnx::ResolveOnlineSttInit;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

TEST(OnlineSttInitDefaults, UnsetRequestGetsTheDocumentedDefaults) {
  const auto s = ResolveOnlineSttInit(OnlineSttInitRequest{});
  EXPECT_EQ(s.modelType, "transducer");
  EXPECT_TRUE(s.enableEndpoint);
  EXPECT_EQ(s.decodingMethod, "greedy_search");
  EXPECT_EQ(s.maxActivePaths, 4);
  EXPECT_FLOAT_EQ(s.hotwordsScore, 1.5f);
  EXPECT_EQ(s.numThreads, 1);
  EXPECT_EQ(s.provider, "cpu");
  EXPECT_FLOAT_EQ(s.dither, 0.f);
  EXPECT_FLOAT_EQ(s.blankPenalty, 0.f);
  EXPECT_FALSE(s.debug);
  EXPECT_FALSE(s.rule1.mustContainNonSilence);
  EXPECT_FLOAT_EQ(s.rule1.minTrailingSilenceSeconds, 2.4f);
  EXPECT_FLOAT_EQ(s.rule1.minUtteranceLengthSeconds, 0.f);
  EXPECT_TRUE(s.rule2.mustContainNonSilence);
  EXPECT_FLOAT_EQ(s.rule2.minTrailingSilenceSeconds, 1.4f);
  EXPECT_FLOAT_EQ(s.rule2.minUtteranceLengthSeconds, 0.f);
  EXPECT_FALSE(s.rule3.mustContainNonSilence);
  EXPECT_FLOAT_EQ(s.rule3.minTrailingSilenceSeconds, 0.f);
  EXPECT_FLOAT_EQ(s.rule3.minUtteranceLengthSeconds, 20.f);
}

TEST(OnlineSttInitDefaults, CallerValuesWinAndRuleTimesConvertFromMs) {
  OnlineSttInitRequest q;
  q.enableEndpoint = false;
  q.decodingMethod = "modified_beam_search";
  q.maxActivePaths = 8;
  q.numThreads = 3;
  q.provider = "xnnpack";
  q.hotwordsScore = 2.5;
  q.rule1MinTrailingSilenceMs = 3000;
  q.rule2MinTrailingSilenceMs = 800;
  q.rule2MustContainNonSilence = false;
  q.rule3MinUtteranceLengthMs = 10000;
  q.rule1MinUtteranceLengthMs = 500;
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_FALSE(s.enableEndpoint);
  EXPECT_EQ(s.decodingMethod, "modified_beam_search");
  EXPECT_EQ(s.maxActivePaths, 8);
  EXPECT_EQ(s.numThreads, 3);
  EXPECT_EQ(s.provider, "xnnpack");
  EXPECT_FLOAT_EQ(s.hotwordsScore, 2.5f);
  EXPECT_FLOAT_EQ(s.rule1.minTrailingSilenceSeconds, 3.f);
  EXPECT_FLOAT_EQ(s.rule2.minTrailingSilenceSeconds, 0.8f);
  EXPECT_FALSE(s.rule2.mustContainNonSilence);
  EXPECT_FLOAT_EQ(s.rule3.minUtteranceLengthSeconds, 10.f);
  EXPECT_FLOAT_EQ(s.rule1.minUtteranceLengthSeconds, 0.5f);
}

TEST(OnlineSttInitDefaults, NegativeAndNonFiniteNumbersAreUnset) {
  for (double bad : {-1.0, -0.001, kNaN, kInf, -kInf}) {
    OnlineSttInitRequest q;
    q.rule1MinTrailingSilenceMs = bad;
    q.rule1MinUtteranceLengthMs = bad;
    q.rule2MinTrailingSilenceMs = bad;
    q.rule2MinUtteranceLengthMs = bad;
    q.rule3MinTrailingSilenceMs = bad;
    q.rule3MinUtteranceLengthMs = bad;
    q.maxActivePaths = bad;
    q.numThreads = bad;
    q.dither = bad;
    q.hotwordsScore = std::isfinite(bad) ? 0.0 : bad;
    q.blankPenalty = std::isfinite(bad) ? 0.0 : bad;
    const auto s = ResolveOnlineSttInit(q);
    EXPECT_FLOAT_EQ(s.rule1.minTrailingSilenceSeconds, 2.4f) << bad;
    EXPECT_FLOAT_EQ(s.rule1.minUtteranceLengthSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(s.rule2.minTrailingSilenceSeconds, 1.4f) << bad;
    EXPECT_FLOAT_EQ(s.rule2.minUtteranceLengthSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(s.rule3.minTrailingSilenceSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(s.rule3.minUtteranceLengthSeconds, 20.f) << bad;
    EXPECT_EQ(s.maxActivePaths, 4) << bad;
    EXPECT_EQ(s.numThreads, 1) << bad;
    EXPECT_FLOAT_EQ(s.dither, 0.f) << bad;
    EXPECT_FLOAT_EQ(s.hotwordsScore, std::isfinite(bad) ? 0.f : 1.5f) << bad;
    EXPECT_FLOAT_EQ(s.blankPenalty, 0.f) << bad;
  }
}

TEST(OnlineSttInitDefaults, ZeroUsedRuleValuesAreUnsetOthersKeepZero) {
  OnlineSttInitRequest q;
  q.rule1MinTrailingSilenceMs = 0;
  q.rule2MinTrailingSilenceMs = 0;
  q.rule3MinUtteranceLengthMs = 0;
  q.rule3MinTrailingSilenceMs = 0;
  q.rule1MinUtteranceLengthMs = 0;
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_FLOAT_EQ(s.rule1.minTrailingSilenceSeconds, 2.4f);
  EXPECT_FLOAT_EQ(s.rule2.minTrailingSilenceSeconds, 1.4f);
  EXPECT_FLOAT_EQ(s.rule3.minUtteranceLengthSeconds, 20.f);
  EXPECT_FLOAT_EQ(s.rule3.minTrailingSilenceSeconds, 0.f);
  EXPECT_FLOAT_EQ(s.rule1.minUtteranceLengthSeconds, 0.f);
}

TEST(OnlineSttInitDefaults, BlankStringsAreUnset) {
  OnlineSttInitRequest q;
  q.modelType = "  ";
  q.decodingMethod = "";
  q.provider = " \t";
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_EQ(s.modelType, "transducer");
  EXPECT_EQ(s.decodingMethod, "greedy_search");
  EXPECT_EQ(s.provider, "cpu");
}

TEST(OnlineSttInitDefaults, ChunkSizeUnsetOrNonPositiveGetsTheDefault) {
  for (double bad : {0.0, -1.0, -6400.0, kNaN, kInf, 3e10}) {
    EXPECT_EQ(sherpaonnx::ResolveOnlineSttChunkSize(bad), 6400) << bad;
    EXPECT_EQ(sherpaonnx::ResolveKwsChunkSize(bad), 1600) << bad;
  }
  EXPECT_EQ(sherpaonnx::ResolveOnlineSttChunkSize(3200), 3200);
  EXPECT_EQ(sherpaonnx::ResolveKwsChunkSize(800), 800);
  EXPECT_EQ(sherpaonnx::ResolveKwsChunkSize(1), 1);
}

TEST(OnlineSttInitDefaults, ParseRequestFromTypedMap) {
  using sherpaonnx::OptionValue;
  sherpaonnx::OptionMap m;
  m["enableEndpoint"] = OptionValue::Bool(false);
  m["maxActivePaths"] = OptionValue::Number(6);
  m["decodingMethod"] = OptionValue::String("modified_beam_search");
  m["rule2MinTrailingSilenceMs"] = OptionValue::Number(900);
  m["hotwordsFile"] = OptionValue::String("/tmp/h.txt");
  OnlineSttInitRequest q;
  std::string err;
  ASSERT_TRUE(sherpaonnx::ParseOnlineSttInitRequest(m, &q, &err)) << err;
  EXPECT_EQ(q.enableEndpoint, std::optional<bool>(false));
  EXPECT_EQ(q.maxActivePaths, std::optional<double>(6));
  EXPECT_FALSE(q.numThreads.has_value());
  EXPECT_FALSE(q.provider.has_value());
  EXPECT_EQ(q.hotwordsFile, "/tmp/h.txt");
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_FALSE(s.enableEndpoint);
  EXPECT_FLOAT_EQ(s.rule2.minTrailingSilenceSeconds, 0.9f);
}

TEST(OnlineSttInitDefaults, ParseRequestRejectsAWronglyTypedValue) {
  using sherpaonnx::OptionValue;
  sherpaonnx::OptionMap m;
  m["numThreads"] = OptionValue::String("4");
  OnlineSttInitRequest q;
  std::string err;
  EXPECT_FALSE(sherpaonnx::ParseOnlineSttInitRequest(m, &q, &err));
  EXPECT_NE(err.find("numThreads"), std::string::npos) << err;
}

}  // namespace
