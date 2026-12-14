#include <gtest/gtest.h>

#include <functional>
#include <utility>
#include <vector>

#include <cmath>
#include <limits>

#include "sherpa-onnx-online-stt-init-defaults.h"

namespace {

using sherpaonnx::OnlineSttInitRequest;
using sherpaonnx::OnlineSttInitSettings;

/** The resolved settings; the request must be accepted. */
OnlineSttInitSettings ResolveOnlineSttInit(const OnlineSttInitRequest& q) {
  OnlineSttInitSettings s;
  std::string err;
  const bool ok = sherpaonnx::ResolveOnlineSttInit(q, &s, &err);
  EXPECT_TRUE(ok) << err;
  return s;
}

/** The error of a rejected request ("" when it was accepted). */
std::string ResolveError(const OnlineSttInitRequest& q) {
  OnlineSttInitSettings s;
  std::string err;
  return sherpaonnx::ResolveOnlineSttInit(q, &s, &err) ? "" : err;
}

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

TEST(OnlineSttInitDefaults, NegativeNumbersAreUnset) {
  for (double bad : {-1.0, -0.001}) {
    OnlineSttInitRequest q;
    q.rule1MinTrailingSilenceMs = bad;
    q.rule1MinUtteranceLengthMs = bad;
    q.rule2MinTrailingSilenceMs = bad;
    q.rule2MinUtteranceLengthMs = bad;
    q.rule3MinTrailingSilenceMs = bad;
    q.rule3MinUtteranceLengthMs = bad;
    // A fraction is rejected (see WholeNumberOptions...); the whole-number options are unset only
    // when negative whole.
    if (bad == std::trunc(bad)) {
      q.maxActivePaths = bad;
      q.numThreads = bad;
    }
    q.dither = bad;
    q.hotwordsScore = 0.0;
    q.blankPenalty = 0.0;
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
    EXPECT_FLOAT_EQ(s.hotwordsScore, 0.f) << bad;
    EXPECT_FLOAT_EQ(s.blankPenalty, 0.f) << bad;
  }
}

TEST(OnlineSttInitDefaults, NonFiniteNumbersAreRejected) {
  // One non-finite rule for every init (OptionMap.h option_rule): an error naming the key.
  for (double bad : {kNaN, kInf, -kInf}) {
    const std::vector<std::pair<std::string, std::function<void(OnlineSttInitRequest&)>>> fields = {
        {"rule1MinTrailingSilenceMs", [&](OnlineSttInitRequest& q) { q.rule1MinTrailingSilenceMs = bad; }},
        {"rule3MinUtteranceLengthMs", [&](OnlineSttInitRequest& q) { q.rule3MinUtteranceLengthMs = bad; }},
        {"maxActivePaths", [&](OnlineSttInitRequest& q) { q.maxActivePaths = bad; }},
        {"numThreads", [&](OnlineSttInitRequest& q) { q.numThreads = bad; }},
        {"dither", [&](OnlineSttInitRequest& q) { q.dither = bad; }},
        {"hotwordsScore", [&](OnlineSttInitRequest& q) { q.hotwordsScore = bad; }},
        {"blankPenalty", [&](OnlineSttInitRequest& q) { q.blankPenalty = bad; }},
    };
    for (const auto& f : fields) {
      OnlineSttInitRequest q;
      f.second(q);
      OnlineSttInitSettings s;
      std::string err;
      EXPECT_FALSE(sherpaonnx::ResolveOnlineSttInit(q, &s, &err)) << f.first << " " << bad;
      EXPECT_EQ(err, "option '" + f.first + "' must be a finite number");
    }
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
  int32_t out = 0;
  for (double unset : {0.0, -1.0, -6400.0}) {
    ASSERT_TRUE(sherpaonnx::ResolveOnlineSttChunkSize(unset, 16000, &out)) << unset;
    EXPECT_EQ(out, 6400) << unset;
  }
  ASSERT_TRUE(sherpaonnx::ResolveOnlineSttChunkSize(3200, 16000, &out));
  EXPECT_EQ(out, 3200);
  ASSERT_TRUE(sherpaonnx::ResolveOnlineSttChunkSize(1, 16000, &out));
  EXPECT_EQ(out, 1);
}

TEST(OnlineSttInitDefaults, ChunkSizeNonWholeOrTooLargeIsRejected) {
  int32_t out = 123;
  for (double bad : {1.5, 6400.5, -0.5, kNaN, kInf, -kInf, 3e10, 480001.0}) {
    EXPECT_FALSE(sherpaonnx::ResolveOnlineSttChunkSize(bad, 16000, &out)) << bad;
  }
  EXPECT_EQ(out, 123);  // untouched
  // The cap is 30 s of audio at the feature's rate.
  EXPECT_EQ(sherpaonnx::StreamingChunkSizeLimit(16000), 480000);
  EXPECT_EQ(sherpaonnx::StreamingChunkSizeLimit(48000), 1440000);
  EXPECT_TRUE(sherpaonnx::ResolveOnlineSttChunkSize(480000, 16000, &out));
  EXPECT_EQ(out, 480000);
  EXPECT_FALSE(sherpaonnx::ResolveOnlineSttChunkSize(480001, 16000, &out));
  EXPECT_TRUE(sherpaonnx::ResolveOnlineSttChunkSize(480001, 24000, &out));
  EXPECT_NE(sherpaonnx::StreamingChunkSizeMessage(16000).find("480000"), std::string::npos);
}

TEST(OnlineSttInitDefaults, WholeNumberOptionsRejectFractionsAndHugeValues) {
  for (double bad : {1.5, 4.0000001, 2.5e-1, 3e9}) {
    OnlineSttInitRequest q;
    q.maxActivePaths = bad;
    const std::string err = ResolveError(q);
    EXPECT_NE(err.find("maxActivePaths"), std::string::npos) << bad << ": " << err;
    EXPECT_NE(err.find("must be a whole number"), std::string::npos) << bad << ": " << err;
    OnlineSttInitRequest t;
    t.numThreads = bad;
    EXPECT_NE(ResolveError(t).find("numThreads"), std::string::npos) << bad;
  }
  OnlineSttInitRequest ok;
  ok.maxActivePaths = 8.0;
  ok.numThreads = 2.0;
  const auto s = ResolveOnlineSttInit(ok);
  EXPECT_EQ(s.maxActivePaths, 8);
  EXPECT_EQ(s.numThreads, 2);
}

TEST(OnlineSttInitDefaults, NumbersBeyondTheFloatRangeAreRejected) {
  OnlineSttInitRequest q;
  q.hotwordsScore = 1e39;
  EXPECT_NE(ResolveError(q).find("hotwordsScore"), std::string::npos);
  OnlineSttInitRequest b;
  b.blankPenalty = -1e39;
  EXPECT_NE(ResolveError(b).find("blankPenalty"), std::string::npos);
  OnlineSttInitRequest d;
  d.dither = 1e39;
  EXPECT_NE(ResolveError(d).find("dither"), std::string::npos);
  OnlineSttInitRequest r;
  r.rule1MinTrailingSilenceMs = 1e43;  // seconds still beyond FLT_MAX
  EXPECT_NE(ResolveError(r).find("rule1MinTrailingSilenceMs"), std::string::npos);
}

TEST(OnlineSttInitDefaults, NegativeHotwordsScoreAndBlankPenaltyPassThrough) {
  OnlineSttInitRequest q;
  q.hotwordsScore = -2.5;
  q.blankPenalty = -0.5;
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_FLOAT_EQ(s.hotwordsScore, -2.5f);
  EXPECT_FLOAT_EQ(s.blankPenalty, -0.5f);
}

TEST(OnlineSttInitDefaults, ModelingUnitAndBpeVocabAreTrimmedOnce) {
  OnlineSttInitRequest q;
  q.modelingUnit = "  bpe\n";
  q.bpeVocab = "\t/path/bpe.vocab ";
  const auto s = ResolveOnlineSttInit(q);
  EXPECT_EQ(s.modelingUnit, "bpe");
  EXPECT_EQ(s.bpeVocab, "/path/bpe.vocab");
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

TEST(OnlineSttInitDefaults, ParseRequestRejectsAnUnsupportedKnownKeyAndIgnoresAnUnknownOne) {
  using sherpaonnx::OptionValue;
  OnlineSttInitRequest q;
  std::string err;
  // An array under a key the parser does not read is ignored (same on both platforms).
  sherpaonnx::OptionMap unknown;
  unknown["notAnOption"] = OptionValue::Unsupported();
  EXPECT_TRUE(sherpaonnx::ParseOnlineSttInitRequest(unknown, &q, &err)) << err;
  // An array under a known key rejects.
  sherpaonnx::OptionMap m;
  m["maxActivePaths"] = OptionValue::Unsupported();
  EXPECT_FALSE(sherpaonnx::ParseOnlineSttInitRequest(m, &q, &err));
  EXPECT_EQ(err, "option 'maxActivePaths' has an unsupported value type");
}

TEST(OnlineSttInitDefaults, ParseRequestIgnoresUnknownKeys) {
  using sherpaonnx::OptionValue;
  sherpaonnx::OptionMap m;
  m["initMode"] = OptionValue::String("auto");
  m["modelDir"] = OptionValue::String("/m");
  m["notAnOption"] = OptionValue::Number(7);
  OnlineSttInitRequest q;
  std::string err;
  ASSERT_TRUE(sherpaonnx::ParseOnlineSttInitRequest(m, &q, &err)) << err;
  EXPECT_FALSE(q.maxActivePaths.has_value());
}

}  // namespace
