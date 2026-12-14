#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "sherpa-onnx-kws-init-defaults.h"

namespace {

using sherpaonnx::KwsInitRequest;
using sherpaonnx::KwsInitSettings;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

KwsInitSettings Resolve(const KwsInitRequest& q) {
  KwsInitSettings s;
  std::string err;
  EXPECT_TRUE(sherpaonnx::ResolveKwsInit(q, &s, &err)) << err;
  return s;
}

std::string ResolveError(const KwsInitRequest& q) {
  KwsInitSettings s;
  std::string err;
  return sherpaonnx::ResolveKwsInit(q, &s, &err) ? "" : err;
}

TEST(KwsInitDefaults, UnsetRequestGetsTheDocumentedDefaults) {
  const KwsInitSettings s = Resolve(KwsInitRequest{});
  EXPECT_FLOAT_EQ(s.keywordsScore, 1.5f);
  EXPECT_FLOAT_EQ(s.keywordsThreshold, 0.25f);
  EXPECT_EQ(s.numTrailingBlanks, 2);
  EXPECT_EQ(s.maxActivePaths, 4);
  EXPECT_EQ(s.numThreads, 1);
  EXPECT_EQ(s.provider, "cpu");
  EXPECT_FALSE(s.debug);
}

TEST(KwsInitDefaults, CallerValuesWin) {
  KwsInitRequest q;
  q.keywordsScore = 3.0;
  q.keywordsThreshold = 0.1;
  q.numTrailingBlanks = 1;
  q.maxActivePaths = 8;
  q.numThreads = 4;
  q.provider = " xnnpack ";
  q.debug = true;
  const KwsInitSettings s = Resolve(q);
  EXPECT_FLOAT_EQ(s.keywordsScore, 3.f);
  EXPECT_FLOAT_EQ(s.keywordsThreshold, 0.1f);
  EXPECT_EQ(s.numTrailingBlanks, 1);
  EXPECT_EQ(s.maxActivePaths, 8);
  EXPECT_EQ(s.numThreads, 4);
  EXPECT_EQ(s.provider, "xnnpack");
  EXPECT_TRUE(s.debug);
}

TEST(KwsInitDefaults, NonFiniteIsRejectedBelowMinimumAndBlankAreUnset) {
  // One non-finite rule for every init (OptionMap.h option_rule): a set value that is not finite
  // is an error naming the key, never a silent default.
  const char* keys[] = {"keywordsScore", "keywordsThreshold", "numTrailingBlanks", "maxActivePaths", "numThreads"};
  for (double bad : {kNaN, kInf, -kInf}) {
    for (int field = 0; field < 5; ++field) {
      KwsInitRequest q;
      if (field == 0) q.keywordsScore = bad;
      if (field == 1) q.keywordsThreshold = bad;
      if (field == 2) q.numTrailingBlanks = bad;
      if (field == 3) q.maxActivePaths = bad;
      if (field == 4) q.numThreads = bad;
      EXPECT_EQ(ResolveError(q), std::string("option '") + keys[field] + "' must be a finite number") << bad;
    }
  }
  KwsInitRequest q;
  q.numThreads = 0;
  q.maxActivePaths = -3;
  q.provider = "  ";
  const KwsInitSettings s = Resolve(q);
  EXPECT_EQ(s.numThreads, 1);
  EXPECT_EQ(s.maxActivePaths, 4);
  EXPECT_EQ(s.provider, "cpu");
}

TEST(KwsInitDefaults, WholeNumberOptionsRejectFractions) {
  KwsInitRequest q;
  q.numTrailingBlanks = 1.5;
  const std::string err = ResolveError(q);
  EXPECT_NE(err.find("numTrailingBlanks"), std::string::npos) << err;
  EXPECT_NE(err.find("must be a whole number"), std::string::npos) << err;
  KwsInitRequest t;
  t.numThreads = 2.5;
  EXPECT_NE(ResolveError(t).find("numThreads"), std::string::npos);
  KwsInitRequest p;
  p.maxActivePaths = 3e9;
  EXPECT_NE(ResolveError(p).find("maxActivePaths"), std::string::npos);
  KwsInitRequest f;
  f.keywordsScore = 1e39;
  EXPECT_NE(ResolveError(f).find("keywordsScore"), std::string::npos);
}

TEST(KwsInitDefaults, ChunkSizeFollowsTheSharedRule) {
  int32_t out = 0;
  for (double unset : {0.0, -1.0, -1600.0}) {
    ASSERT_TRUE(sherpaonnx::ResolveKwsChunkSize(unset, 16000, &out)) << unset;
    EXPECT_EQ(out, 1600) << unset;
  }
  ASSERT_TRUE(sherpaonnx::ResolveKwsChunkSize(800, 16000, &out));
  EXPECT_EQ(out, 800);
  for (double bad : {1.5, kNaN, kInf, 3e10, 480001.0}) {
    EXPECT_FALSE(sherpaonnx::ResolveKwsChunkSize(bad, 16000, &out)) << bad;
  }
}

TEST(KwsInitDefaults, ParseRequestFromTypedMapIgnoresUnknownKeysAndRejectsUnsupportedKnownKeys) {
  using sherpaonnx::OptionValue;
  sherpaonnx::OptionMap m;
  m["keywordsScore"] = OptionValue::Number(2.5);
  m["provider"] = OptionValue::String("cpu");
  m["encoder"] = OptionValue::String("/m/encoder.onnx");  // a path key: ignored here
  KwsInitRequest q;
  std::string err;
  ASSERT_TRUE(sherpaonnx::ParseKwsInitRequest(m, &q, &err)) << err;
  EXPECT_EQ(q.keywordsScore, std::optional<double>(2.5));
  EXPECT_FALSE(q.maxActivePaths.has_value());

  // An array under a key the parser does not read is ignored like any unknown key.
  m["notAnOption"] = OptionValue::Unsupported();
  ASSERT_TRUE(sherpaonnx::ParseKwsInitRequest(m, &q, &err)) << err;
  EXPECT_EQ(q.keywordsScore, std::optional<double>(2.5));

  // An array under a known key rejects.
  m["debug"] = OptionValue::Unsupported();
  EXPECT_FALSE(sherpaonnx::ParseKwsInitRequest(m, &q, &err));
  EXPECT_EQ(err, "option 'debug' has an unsupported value type");

  sherpaonnx::OptionMap w;
  w["numThreads"] = OptionValue::String("2");
  EXPECT_FALSE(sherpaonnx::ParseKwsInitRequest(w, &q, &err));
  EXPECT_NE(err.find("numThreads"), std::string::npos) << err;
}

}  // namespace
