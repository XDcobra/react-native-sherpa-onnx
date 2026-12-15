// Host tests of the shared keyword spotting init (both platforms): the defaults, the option rows
// (a negative keywordsScore passes through, counts below their minimum take the default, a set
// value that is not usable names its key), the required model paths (a missing one is an invalid
// option), the engine config invariants, the error kinds (-> the KWS code row) and the chunk size
// rule of a pipeline start.
//
// Quantization: the init detects no model natively. The TS layer resolves a model source to its
// files (detectKwsModel with the quantization of the source) before the init, so the quantization
// is applied there and there is no native Detect call to pass it to (the detect-with-quantization
// host tests live in model_detect_test).
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>

#include "OptionMap.h"
#include "sherpa-onnx-kws-init-defaults.h"
#include "sherpa-onnx-kws-init.h"

namespace {

using sherpaonnx::KwsEngineConfig;
using sherpaonnx::kKwsCodes;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveKwsInit;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

OptionMap Opts(std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m;
  m["encoder"] = OptionValue::String("/m/encoder.onnx");
  m["decoder"] = OptionValue::String("/m/decoder.onnx");
  m["joiner"] = OptionValue::String("/m/joiner.onnx");
  m["tokens"] = OptionValue::String("/m/tokens.txt");
  m["keywords"] = OptionValue::String("/m/keywords.txt");
  for (const auto& kv : extra) m[kv.first] = kv.second;
  return m;
}

KwsEngineConfig Resolve(const OptionMap& options) {
  KwsEngineConfig c;
  const SoInitError e = ResolveKwsInit(options, {}, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  return c;
}

SoInitError ResolveFail(const OptionMap& options) {
  KwsEngineConfig c;
  return ResolveKwsInit(options, {}, &c);
}

TEST(KwsInitResolve, UnsetOptionsGetTheDocumentedDefaults) {
  const KwsEngineConfig c = Resolve(Opts());
  EXPECT_FLOAT_EQ(c.keywordsScore, 1.5f);
  EXPECT_FLOAT_EQ(c.keywordsThreshold, 0.25f);
  EXPECT_EQ(c.numTrailingBlanks, 2);
  EXPECT_EQ(c.maxActivePaths, 4);
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  EXPECT_EQ(c.encoder, "/m/encoder.onnx");
  EXPECT_EQ(c.keywordsFile, "/m/keywords.txt");
}

TEST(KwsInitResolve, CallerValuesWinAndTextIsTrimmed) {
  const KwsEngineConfig c = Resolve(Opts({{"keywordsScore", OptionValue::Number(3.0)},
                                          {"keywordsThreshold", OptionValue::Number(0.1)},
                                          {"numTrailingBlanks", OptionValue::Number(1)},
                                          {"maxActivePaths", OptionValue::Number(8)},
                                          {"numThreads", OptionValue::Number(4)},
                                          {"provider", OptionValue::String(" xnnpack ")},
                                          {"debug", OptionValue::Bool(true)},
                                          {"encoder", OptionValue::String("  /m/e2.onnx ")}}));
  EXPECT_FLOAT_EQ(c.keywordsScore, 3.f);
  EXPECT_FLOAT_EQ(c.keywordsThreshold, 0.1f);
  EXPECT_EQ(c.numTrailingBlanks, 1);
  EXPECT_EQ(c.maxActivePaths, 8);
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "xnnpack");
  EXPECT_TRUE(c.debug);
  EXPECT_EQ(c.encoder, "/m/e2.onnx");
}

TEST(KwsInitResolve, ANegativeKeywordsScoreAndThresholdPassThrough) {
  const KwsEngineConfig c = Resolve(
      Opts({{"keywordsScore", OptionValue::Number(-0.5)}, {"keywordsThreshold", OptionValue::Number(-1.0)}}));
  EXPECT_FLOAT_EQ(c.keywordsScore, -0.5f);
  EXPECT_FLOAT_EQ(c.keywordsThreshold, -1.0f);
}

TEST(KwsInitResolve, CountsBelowTheirMinimumAndBlankProviderTakeTheDefault) {
  const KwsEngineConfig c = Resolve(Opts({{"numThreads", OptionValue::Number(0)},
                                          {"maxActivePaths", OptionValue::Number(-3)},
                                          {"numTrailingBlanks", OptionValue::Number(-1)},
                                          {"provider", OptionValue::String("  ")}}));
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.maxActivePaths, 4);
  EXPECT_EQ(c.numTrailingBlanks, 2);
  EXPECT_EQ(c.provider, "cpu");
  // numTrailingBlanks 0 is valid (its minimum).
  EXPECT_EQ(Resolve(Opts({{"numTrailingBlanks", OptionValue::Number(0)}})).numTrailingBlanks, 0);
}

TEST(KwsInitResolve, NonFiniteWrongTypeAndFractionsAreInvalidOptionsNamingTheKey) {
  const char* keys[] = {"keywordsScore", "keywordsThreshold", "numTrailingBlanks", "maxActivePaths", "numThreads"};
  for (const char* key : keys) {
    for (double bad : {kNaN, kInf, -kInf}) {
      const SoInitError e = ResolveFail(Opts({{key, OptionValue::Number(bad)}}));
      EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << key;
      EXPECT_EQ(e.key, key);
      EXPECT_EQ(e.message, std::string("option '") + key + "' must be a finite number") << key << " " << bad;
    }
  }
  for (const char* key : {"numTrailingBlanks", "maxActivePaths", "numThreads"}) {
    const SoInitError e = ResolveFail(Opts({{key, OptionValue::Number(1.5)}}));
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
    EXPECT_NE(e.message.find("must be a whole number"), std::string::npos) << e.message;
  }
  EXPECT_NE(ResolveFail(Opts({{"maxActivePaths", OptionValue::Number(3e9)}})).message.find("maxActivePaths"),
            std::string::npos);
  EXPECT_NE(ResolveFail(Opts({{"keywordsScore", OptionValue::Number(1e39)}})).message.find("keywordsScore"),
            std::string::npos);
  EXPECT_EQ(ResolveFail(Opts({{"numThreads", OptionValue::String("2")}})).key, "numThreads");
  EXPECT_EQ(ResolveFail(Opts({{"debug", OptionValue::Unsupported()}})).message,
            "option 'debug' has an unsupported value type");
}

TEST(KwsInitResolve, AMissingRequiredPathIsAnInvalidOptionNamingEveryMissingKey) {
  OptionMap m = Opts();
  m.erase("joiner");
  m["tokens"] = OptionValue::String("   ");
  const SoInitError e = ResolveFail(m);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "keyword spotting: missing required paths in options: joiner, tokens");
  EXPECT_STREQ(kKwsCodes.codeFor(e.kind), "KWS_INVALID_ARGUMENT");
  EXPECT_EQ(ResolveFail({}).message,
            "keyword spotting: missing required paths in options: encoder, decoder, joiner, tokens, keywords");
}

TEST(KwsInitResolve, TheRowsAreCheckedBeforeThePaths) {
  OptionMap m;
  m["numThreads"] = OptionValue::Number(1.5);
  EXPECT_EQ(ResolveFail(m).key, "numThreads");
}

TEST(KwsInitResolve, TheConfigInvariants) {
  std::string error;
  KwsEngineConfig c = Resolve(Opts());
  EXPECT_TRUE(sherpaonnx::KwsEngineConfigInvariants(c, &error)) << error;
  KwsEngineConfig bad = c;
  bad.encoder.clear();
  EXPECT_FALSE(sherpaonnx::KwsEngineConfigInvariants(bad, &error));
  EXPECT_NE(error.find("encoder"), std::string::npos) << error;
  bad = c;
  bad.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::KwsEngineConfigInvariants(bad, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  bad = c;
  bad.maxActivePaths = 0;
  EXPECT_FALSE(sherpaonnx::KwsEngineConfigInvariants(bad, &error));
  bad = c;
  bad.numTrailingBlanks = -1;
  EXPECT_FALSE(sherpaonnx::KwsEngineConfigInvariants(bad, &error));
  bad = c;
  bad.provider.clear();
  EXPECT_FALSE(sherpaonnx::KwsEngineConfigInvariants(bad, &error));
  // A negative keywordsScore is valid.
  bad = c;
  bad.keywordsScore = -2.f;
  EXPECT_TRUE(sherpaonnx::KwsEngineConfigInvariants(bad, &error)) << error;
}

TEST(KwsInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kInvalidOption), "KWS_INVALID_ARGUMENT");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kModel), "KWS_INIT_FAILED");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kDetect), "KWS_INIT_FAILED");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kLoad), "KWS_INIT_FAILED");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kOutOfMemory), "KWS_OUT_OF_MEMORY");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kProvider), "KWS_PROVIDER_FAILED");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kBusy), "KWS_INSTANCE_BUSY");
  EXPECT_STREQ(kKwsCodes.codeFor(SoInitErrorKind::kInstance), "KWS_INSTANCE_NOT_FOUND");
}

TEST(KwsInitResolve, ALoadFailureMapsToTheKindOfItsCause) {
  EXPECT_EQ(sherpaonnx::KwsLoadError(true, false, "x").kind, SoInitErrorKind::kOutOfMemory);
  EXPECT_EQ(sherpaonnx::KwsLoadError(false, true, "x").kind, SoInitErrorKind::kProvider);
  const SoInitError e = sherpaonnx::KwsLoadError(false, false, "");
  EXPECT_EQ(e.kind, SoInitErrorKind::kLoad);
  EXPECT_FALSE(e.message.empty());
}

TEST(KwsInitResolve, ChunkSizeFollowsTheSharedRule) {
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

}  // namespace
