// Host tests of the shared streaming STT init (ResolveOnlineSttInit): the defaults, the option
// rows (signed scores, rule times from ms), the envelope rules, the auto scan (quantization
// included), the custom path validation, the QNN path rules, the error kinds and the pipeline
// chunk size rule. Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-online-stt-init-defaults.h"
#include "sherpa-onnx-online-stt-init.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::kOnlineSttInitRows;
using sherpaonnx::kSttCodes;
using sherpaonnx::OnlineSttEngineConfig;
using sherpaonnx::OnlineSttModelKind;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveOnlineSttInit;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
namespace fs = std::filesystem;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

OptionMap Opts(std::initializer_list<std::pair<const char*, OptionValue>> items) {
  OptionMap m;
  for (const auto& kv : items) m[kv.first] = kv.second;
  return m;
}
OptionValue S(const char* v) { return OptionValue::String(v); }
OptionValue N(double v) { return OptionValue::Number(v); }
OptionValue B(bool v) { return OptionValue::Bool(v); }

OptionMap Custom(std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["initMode"] = S("custom");
  return m;
}
const OptionMap kTransducerPaths =
    Opts({{"encoder", S("/m/e.onnx")}, {"decoder", S("/m/d.onnx")}, {"joiner", S("/m/j.onnx")}, {"tokens", S("/m/t.txt")}});

/** The resolved config of a custom transducer init; the options must be accepted. */
OnlineSttEngineConfig Resolved(OptionMap options = Custom()) {
  OnlineSttEngineConfig c;
  const SoInitError e = ResolveOnlineSttInit(options, kTransducerPaths, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  return c;
}

/** The error of rejected options (kNone when they were accepted). */
SoInitError Error(const OptionMap& options, const OptionMap& paths = kTransducerPaths) {
  OnlineSttEngineConfig c;
  return ResolveOnlineSttInit(options, paths, &c);
}

struct ModelDir {
  fs::path root;
  explicit ModelDir(const std::string& name, const std::vector<std::string>& files) {
    root = fs::temp_directory_path() / ("online_stt_init_" + std::to_string(std::rand()));
    fs::create_directories(root / name);
    root /= name;
    for (const auto& f : files) std::ofstream(root / f) << "x";
  }
  ~ModelDir() { fs::remove_all(root.parent_path()); }
  std::string str() const { return root.string(); }
};

}  // namespace

TEST(OnlineSttInitResolve, UnsetOptionsGetTheDocumentedDefaults) {
  const OnlineSttEngineConfig c = Resolved();
  EXPECT_EQ(c.modelType, "transducer");
  EXPECT_EQ(c.kind, OnlineSttModelKind::kTransducer);
  EXPECT_TRUE(c.custom);
  EXPECT_TRUE(c.enableEndpoint);
  EXPECT_EQ(c.decodingMethod, "greedy_search");
  EXPECT_EQ(c.maxActivePaths, 4);
  EXPECT_FLOAT_EQ(c.hotwordsScore, 1.5f);
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FLOAT_EQ(c.dither, 0.f);
  EXPECT_FLOAT_EQ(c.blankPenalty, 0.f);
  EXPECT_FALSE(c.debug);
  EXPECT_FALSE(c.rule1MustContainNonSilence);
  EXPECT_FLOAT_EQ(c.rule1MinTrailingSilenceSeconds, 2.4f);
  EXPECT_FLOAT_EQ(c.rule1MinUtteranceLengthSeconds, 0.f);
  EXPECT_TRUE(c.rule2MustContainNonSilence);
  EXPECT_FLOAT_EQ(c.rule2MinTrailingSilenceSeconds, 1.4f);
  EXPECT_FLOAT_EQ(c.rule2MinUtteranceLengthSeconds, 0.f);
  EXPECT_FALSE(c.rule3MustContainNonSilence);
  EXPECT_FLOAT_EQ(c.rule3MinTrailingSilenceSeconds, 0.f);
  EXPECT_FLOAT_EQ(c.rule3MinUtteranceLengthSeconds, 20.f);
  EXPECT_EQ(c.hotwordsFile, "");
  EXPECT_EQ(c.paths.at("encoder"), "/m/e.onnx");
  EXPECT_EQ(sherpaonnx::OnlineSttEngineConfigInvariants(c), "");
}

TEST(OnlineSttInitResolve, CallerValuesWinAndRuleTimesConvertFromMs) {
  const OnlineSttEngineConfig c = Resolved(Custom({{"enableEndpoint", B(false)},
                                                   {"decodingMethod", S("modified_beam_search")},
                                                   {"maxActivePaths", N(8)},
                                                   {"numThreads", N(3)},
                                                   {"provider", S("xnnpack")},
                                                   {"hotwordsScore", N(2.5)},
                                                   {"rule1MinTrailingSilenceMs", N(3000)},
                                                   {"rule2MinTrailingSilenceMs", N(800)},
                                                   {"rule2MustContainNonSilence", B(false)},
                                                   {"rule3MinUtteranceLengthMs", N(10000)},
                                                   {"rule1MinUtteranceLengthMs", N(500)}}));
  EXPECT_FALSE(c.enableEndpoint);
  EXPECT_EQ(c.decodingMethod, "modified_beam_search");
  EXPECT_EQ(c.maxActivePaths, 8);
  EXPECT_EQ(c.numThreads, 3);
  EXPECT_EQ(c.provider, "xnnpack");
  EXPECT_FLOAT_EQ(c.hotwordsScore, 2.5f);
  EXPECT_FLOAT_EQ(c.rule1MinTrailingSilenceSeconds, 3.f);
  EXPECT_FLOAT_EQ(c.rule2MinTrailingSilenceSeconds, 0.8f);
  EXPECT_FALSE(c.rule2MustContainNonSilence);
  EXPECT_FLOAT_EQ(c.rule3MinUtteranceLengthSeconds, 10.f);
  EXPECT_FLOAT_EQ(c.rule1MinUtteranceLengthSeconds, 0.5f);
}

TEST(OnlineSttInitResolve, NegativeNumbersAreUnsetWhereNegativeHasNoMeaning) {
  for (double bad : {-1.0, -0.001}) {
    OptionMap m = Custom({{"rule1MinTrailingSilenceMs", N(bad)},
                          {"rule1MinUtteranceLengthMs", N(bad)},
                          {"rule2MinTrailingSilenceMs", N(bad)},
                          {"rule2MinUtteranceLengthMs", N(bad)},
                          {"rule3MinTrailingSilenceMs", N(bad)},
                          {"rule3MinUtteranceLengthMs", N(bad)}});
    // A fraction is rejected for a whole-number option; a negative whole number is unset.
    if (bad == std::trunc(bad)) {
      m["maxActivePaths"] = N(bad);
      m["numThreads"] = N(bad);
    }
    const OnlineSttEngineConfig c = Resolved(m);
    EXPECT_FLOAT_EQ(c.rule1MinTrailingSilenceSeconds, 2.4f) << bad;
    EXPECT_FLOAT_EQ(c.rule1MinUtteranceLengthSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(c.rule2MinTrailingSilenceSeconds, 1.4f) << bad;
    EXPECT_FLOAT_EQ(c.rule2MinUtteranceLengthSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(c.rule3MinTrailingSilenceSeconds, 0.f) << bad;
    EXPECT_FLOAT_EQ(c.rule3MinUtteranceLengthSeconds, 20.f) << bad;
    EXPECT_EQ(c.maxActivePaths, 4) << bad;
    EXPECT_EQ(c.numThreads, 1) << bad;
  }
}

TEST(OnlineSttInitResolve, NegativeDitherIsAnInvalidOption) {
  // The one rule of every non-negative row (it used to fall back to the default here only).
  const SoInitError e = Error(Custom({{"dither", N(-0.001)}}));
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "dither");
  EXPECT_EQ(e.message, "option 'dither' must not be negative");
  EXPECT_FLOAT_EQ(Resolved(Custom({{"dither", N(0.5)}})).dither, 0.5f);
}

TEST(OnlineSttInitResolve, NonFiniteNumbersAreRejected) {
  // One non-finite rule for every init (OptionMap.h option_rule): an error naming the key.
  for (double bad : {kNaN, kInf, -kInf}) {
    for (const char* key : {"rule1MinTrailingSilenceMs", "rule3MinUtteranceLengthMs", "maxActivePaths", "numThreads",
                            "dither", "hotwordsScore", "blankPenalty"}) {
      const SoInitError e = Error(Custom({{key, N(bad)}}));
      EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << key << " " << bad;
      EXPECT_EQ(e.key, key);
      EXPECT_EQ(e.message, std::string("option '") + key + "' must be a finite number");
    }
  }
}

TEST(OnlineSttInitResolve, ZeroUsedRuleValuesAreUnsetOthersKeepZero) {
  const OnlineSttEngineConfig c = Resolved(Custom({{"rule1MinTrailingSilenceMs", N(0)},
                                                   {"rule2MinTrailingSilenceMs", N(0)},
                                                   {"rule3MinUtteranceLengthMs", N(0)},
                                                   {"rule3MinTrailingSilenceMs", N(0)},
                                                   {"rule1MinUtteranceLengthMs", N(0)}}));
  EXPECT_FLOAT_EQ(c.rule1MinTrailingSilenceSeconds, 2.4f);
  EXPECT_FLOAT_EQ(c.rule2MinTrailingSilenceSeconds, 1.4f);
  EXPECT_FLOAT_EQ(c.rule3MinUtteranceLengthSeconds, 20.f);
  EXPECT_FLOAT_EQ(c.rule3MinTrailingSilenceSeconds, 0.f);
  EXPECT_FLOAT_EQ(c.rule1MinUtteranceLengthSeconds, 0.f);
}

TEST(OnlineSttInitResolve, BlankStringsAreUnset) {
  const OnlineSttEngineConfig c =
      Resolved(Custom({{"modelType", S("  ")}, {"decodingMethod", S("")}, {"provider", S(" \t")}}));
  EXPECT_EQ(c.modelType, "transducer");
  EXPECT_EQ(c.decodingMethod, "greedy_search");
  EXPECT_EQ(c.provider, "cpu");
}

TEST(OnlineSttInitResolve, WholeNumberOptionsRejectFractionsAndHugeValues) {
  for (double bad : {1.5, 4.0000001, 2.5e-1, 3e9}) {
    for (const char* key : {"maxActivePaths", "numThreads"}) {
      const SoInitError e = Error(Custom({{key, N(bad)}}));
      EXPECT_EQ(e.key, key) << bad;
      EXPECT_NE(e.message.find("must be a whole number"), std::string::npos) << bad << ": " << e.message;
    }
  }
  const OnlineSttEngineConfig c = Resolved(Custom({{"maxActivePaths", N(8.0)}, {"numThreads", N(2.0)}}));
  EXPECT_EQ(c.maxActivePaths, 8);
  EXPECT_EQ(c.numThreads, 2);
}

TEST(OnlineSttInitResolve, NumbersBeyondTheFloatRangeAreRejected) {
  EXPECT_EQ(Error(Custom({{"hotwordsScore", N(1e39)}})).key, "hotwordsScore");
  EXPECT_EQ(Error(Custom({{"blankPenalty", N(-1e39)}})).key, "blankPenalty");
  EXPECT_EQ(Error(Custom({{"dither", N(1e39)}})).key, "dither");
  // Seconds still beyond FLT_MAX.
  EXPECT_EQ(Error(Custom({{"rule1MinTrailingSilenceMs", N(1e43)}})).key, "rule1MinTrailingSilenceMs");
}

TEST(OnlineSttInitResolve, NegativeHotwordsScoreAndBlankPenaltyPassThrough) {
  const OnlineSttEngineConfig c = Resolved(Custom({{"hotwordsScore", N(-2.5)}, {"blankPenalty", N(-0.5)}}));
  EXPECT_FLOAT_EQ(c.hotwordsScore, -2.5f);
  EXPECT_FLOAT_EQ(c.blankPenalty, -0.5f);
}

TEST(OnlineSttInitResolve, TextOptionsAreTrimmedOnce) {
  const OnlineSttEngineConfig c = Resolved(Custom({{"modelingUnit", S("  bpe\n")},
                                                   {"bpeVocab", S("\t/path/bpe.vocab ")},
                                                   {"hotwordsFile", S(" /h.txt ")},
                                                   {"ruleFsts", S(" /a.fst ")},
                                                   {"ruleFars", S(" /r.far ")}}));
  EXPECT_EQ(c.modelingUnit, "bpe");
  EXPECT_EQ(c.bpeVocab, "/path/bpe.vocab");
  EXPECT_EQ(c.hotwordsFile, "/h.txt");
  EXPECT_EQ(c.ruleFsts, "/a.fst");
  EXPECT_EQ(c.ruleFars, "/r.far");
}

TEST(OnlineSttInitResolve, WrongTypeAndUnsupportedValuesNameTheKey) {
  SoInitError e = Error(Custom({{"numThreads", S("4")}}));
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  EXPECT_NE(e.message.find("numThreads"), std::string::npos);
  e = Error(Custom({{"maxActivePaths", OptionValue::Unsupported()}}));
  EXPECT_EQ(e.message, "option 'maxActivePaths' has an unsupported value type");
  // A key the init does not know is ignored, whatever its value.
  EXPECT_FALSE(Error(Custom({{"notAnOption", OptionValue::Unsupported()}})).failed());
}

TEST(OnlineSttInitResolve, TheRowKeysAreThePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kOnlineSttInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{
                      "numThreads", "provider", "debug", "enableEndpoint", "decodingMethod", "maxActivePaths",
                      "hotwordsScore", "blankPenalty", "dither", "rule1MustContainNonSilence",
                      "rule1MinTrailingSilenceMs", "rule1MinUtteranceLengthMs", "rule2MustContainNonSilence",
                      "rule2MinTrailingSilenceMs", "rule2MinUtteranceLengthMs", "rule3MustContainNonSilence",
                      "rule3MinTrailingSilenceMs", "rule3MinUtteranceLengthMs", "hotwordsFile", "ruleFsts",
                      "ruleFars", "modelingUnit", "bpeVocab"}));
}

TEST(OnlineSttInitResolve, CustomInitRules) {
  OnlineSttEngineConfig c;
  // The accepted kinds in the message come from the model kind table; "auto" is not a streaming type.
  SoInitError e = ResolveOnlineSttInit(Custom({{"modelType", S("not_a_real_model")}}), kTransducerPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  EXPECT_EQ(e.message, "option 'modelType' must be " + sherpaonnx::OnlineSttModelKindChoices());
  e = ResolveOnlineSttInit(Custom({{"modelType", S("auto")}}), kTransducerPaths, &c);
  EXPECT_EQ(e.key, "modelType");
  // Paths are required; a blank one is dropped.
  e = ResolveOnlineSttInit(Custom(), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  // Missing paths among others: an invalid option (as the TS validation) with the shared message.
  e = ResolveOnlineSttInit(Custom(), Opts({{"encoder", S("/e")}, {"tokens", S("/t")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("missing required paths in modelPaths: "), std::string::npos) << e.message;
  // The type is read with the kind table rule and written canonically (ctc is zipformer2_ctc).
  e = ResolveOnlineSttInit(Custom({{"modelType", S(" CTC ")}}), Opts({{"model", S("/m/m.onnx")}, {"tokens", S("/t")}}),
                           &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.kind, OnlineSttModelKind::kZipformer2Ctc);
  EXPECT_EQ(c.modelType, "zipformer2_ctc");
  EXPECT_EQ(c.paths.at("model"), "/m/m.onnx");
}

TEST(OnlineSttInitResolve, QnnPathRules) {
  OnlineSttEngineConfig c;
  const OptionMap qnn = Opts({{"qnnEncoder", S("/q/encoder.bin")}, {"qnnDecoder", S("/q/decoder.bin")},
                              {"qnnJoiner", S("/q/joiner.bin")}, {"tokens", S("/q/tokens.txt")}});
  // Context binaries that are no files fail before any engine is touched.
  SoInitError e = ResolveOnlineSttInit(Custom(), qnn, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("is not an existing file"), std::string::npos) << e.message;
  // The ONNX keys of the type next to the qnn keys is the mixing rule.
  OptionMap mixed = qnn;
  mixed["encoder"] = S("/m/e.onnx");
  e = ResolveOnlineSttInit(Custom(), mixed, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
}

TEST(OnlineSttInitResolve, AutoInitScansAndPassesTheQuantization) {
  ModelDir dir("paraformer", {"encoder.onnx", "encoder.int8.onnx", "decoder.onnx", "decoder.int8.onnx", "tokens.txt"});
  OnlineSttEngineConfig c;
  SoInitError e = ResolveOnlineSttInit(Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("paraformer")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.custom);
  EXPECT_EQ(c.kind, OnlineSttModelKind::kParaformer);
  EXPECT_EQ(c.modelDir, dir.str());
  EXPECT_FALSE(c.paths.at("encoder").empty());
  // The quantization of the request reaches the scan on both platforms.
  e = ResolveOnlineSttInit(
      Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("paraformer")}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.at("encoder").find("int8"), std::string::npos) << c.paths.at("encoder");
  EXPECT_NE(c.paths.at("decoder").find("int8"), std::string::npos);
}

TEST(OnlineSttInitResolve, AutoInitRules) {
  OnlineSttEngineConfig c;
  SoInitError e = ResolveOnlineSttInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveOnlineSttInit(Opts({{"modelDir", S("/no/such/online/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INIT_FAILED");
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  ModelDir empty("empty", {});
  e = ResolveOnlineSttInit(Opts({{"modelDir", S(empty.str().c_str())}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("transducer"), std::string::npos) << e.message;
  e = ResolveOnlineSttInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.key, "initMode");
  // The rows run before the model I/O.
  e = ResolveOnlineSttInit(Opts({{"modelDir", S("/no/such/online/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(OnlineSttInitResolve, LoadErrorKindsAndInvariants) {
  sherpaonnx::OnlineSttInitResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::OnlineSttLoadError(r).kind, SoInitErrorKind::kLoad);
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::OnlineSttLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.errorCode = "STT_OUT_OF_MEMORY";
  EXPECT_EQ(sherpaonnx::OnlineSttLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.errorCode = "STT_INVALID_ARGUMENT";
  EXPECT_EQ(sherpaonnx::OnlineSttLoadError(r).kind, SoInitErrorKind::kInvalidOption);

  OnlineSttEngineConfig c = Resolved();
  c.numThreads = 0;
  EXPECT_NE(sherpaonnx::OnlineSttEngineConfigInvariants(c).find("numThreads"), std::string::npos);
  c = Resolved();
  c.kind = OnlineSttModelKind::kUnknown;
  EXPECT_NE(sherpaonnx::OnlineSttEngineConfigInvariants(c), "");
}

TEST(OnlineSttInitResolve, ChunkSizeUnsetOrNonPositiveGetsTheDefault) {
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

TEST(OnlineSttInitResolve, ChunkSizeNonWholeOrTooLargeIsRejected) {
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

// ---- hotwords tokenization: value checks at resolve time (no load, nothing released) ---------------

TEST(OnlineSttInitResolve, ModelingUnitValuesAreChecked) {
  SoInitError e = Error(Custom({{"modelingUnit", S("phone")}}));
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelingUnit");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("STT_MODELING_UNIT_INVALID"), std::string::npos) << e.message;
  e = Error(Custom({{"modelingUnit", S("bpe")}}));
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_NE(e.message.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << e.message;
  // The option or the vocabulary of the model paths satisfies a BPE unit; a CJK unit needs none.
  EXPECT_FALSE(Error(Custom({{"modelingUnit", S("cjkchar+bpe")}, {"bpeVocab", S("/m/b.vocab")}})).failed());
  OptionMap withVocab = kTransducerPaths;
  withVocab["bpeVocab"] = S("/m/b.vocab");
  EXPECT_FALSE(Error(Custom({{"modelingUnit", S("bpe")}}), withVocab).failed());
  EXPECT_FALSE(Error(Custom({{"modelingUnit", S("cjkchar")}})).failed());
}
