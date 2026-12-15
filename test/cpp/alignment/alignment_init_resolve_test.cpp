// Host tests of the shared alignment init (one Resolve for both platforms): the defaults, the
// option rows (numThreads: unset = 0 = the ONNX Runtime default, a set value >= 1), the no-model
// engine, the init mode rules, the model kind rules, the model detection of an auto init (the
// quantization included), the custom path validation (a missing required path is an invalid
// option), the error kinds (-> the alignment code row) and the engine config invariants.
// Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "alignment-engine-config.h"
#include "sherpa-onnx-alignment-init-defaults.h"
#include "sherpa-onnx-alignment-init.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::AlignmentEngineConfig;
using sherpaonnx::AlignmentInitDefaults;
using sherpaonnx::kAlignmentCodes;
using sherpaonnx::kAlignmentInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveAlignmentInit;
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

struct ModelDir {
  fs::path root;
  explicit ModelDir(const std::string& name, const std::vector<std::string>& files) {
    root = fs::temp_directory_path() / ("alignment_init_resolve_" + std::to_string(std::rand()));
    fs::create_directories(root / name);
    root /= name;
    for (const auto& f : files) std::ofstream(root / f) << "x";
  }
  ~ModelDir() { fs::remove_all(root.parent_path()); }
  std::string str() const { return root.string(); }
};

OptionMap Custom(std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["initMode"] = S("custom");
  m["modelType"] = S("wav2vec2");
  return m;
}
const OptionMap kPaths = Opts({{"model", S("/m/model.onnx")}, {"vocab", S("/m/vocab.json")}});

}  // namespace

TEST(AlignmentInitResolve, NoModelIsAnEngineWithoutASessionAndRunsNoDetection) {
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit({}, {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.hasModel);
  EXPECT_EQ(c.modelPath, "");
  EXPECT_EQ(c.vocabPath, "");
  // The scalar rows still apply to an engine without a model.
  EXPECT_EQ(c.numThreads, 0);
  EXPECT_EQ(c.provider, "cpu");
  // Options without a model are checked too: an invalid scalar is not silently dropped.
  e = ResolveAlignmentInit(Opts({{"numThreads", N(1.5)}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  // A model-specific option without modelDir/model is invalid, not silently dropped.
  e = ResolveAlignmentInit(Opts({{"modelType", S("wav2vec2")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  e = ResolveAlignmentInit(Opts({{"quantization", S("int8")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "quantization");
  e = ResolveAlignmentInit(Opts({{"modelType", S("auto")}}), {}, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  // Blank strings of the envelope are unset: still no model.
  e = ResolveAlignmentInit(Opts({{"modelDir", S("  ")}, {"modelType", S(" ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.hasModel);
}

TEST(AlignmentInitResolve, DefaultsComeFromTheSingleSource) {
  // The ONNX Runtime default is 0, not the 1 of the other modules.
  EXPECT_EQ(AlignmentInitDefaults::kNumThreads, 0);
  EXPECT_STREQ(AlignmentInitDefaults::kProvider, "cpu");
  AlignmentEngineConfig c;
  EXPECT_EQ(c.numThreads, AlignmentInitDefaults::kNumThreads);
  EXPECT_EQ(c.provider, AlignmentInitDefaults::kProvider);
}

TEST(AlignmentInitResolve, CustomInitDefaults) {
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit(Custom(), kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_TRUE(c.hasModel);
  EXPECT_EQ(c.modelPath, "/m/model.onnx");
  EXPECT_EQ(c.vocabPath, "/m/vocab.json");
  EXPECT_EQ(c.modelType, "wav2vec2");
  EXPECT_EQ(c.numThreads, 0);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_EQ(c.quantization, "");
  // The vocabulary is optional.
  e = ResolveAlignmentInit(Custom(), Opts({{"model", S("/m/model.onnx")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.vocabPath, "");
}

TEST(AlignmentInitResolve, NumThreadsUnsetZeroOrNegativeIsOrtsChoiceAndASetValueIsWhole) {
  AlignmentEngineConfig c;
  ASSERT_FALSE(ResolveAlignmentInit(Custom(), kPaths, &c).failed());
  EXPECT_EQ(c.numThreads, 0);
  ASSERT_FALSE(ResolveAlignmentInit(Custom({{"numThreads", N(2)}}), kPaths, &c).failed());
  EXPECT_EQ(c.numThreads, 2);
  ASSERT_FALSE(ResolveAlignmentInit(Custom({{"numThreads", N(1)}}), kPaths, &c).failed());
  EXPECT_EQ(c.numThreads, 1);
  // 0 and negatives are valid: ONNX Runtime picks the thread count.
  for (double zero : {0.0, -1.0}) {
    ASSERT_FALSE(ResolveAlignmentInit(Custom({{"numThreads", N(zero)}}), kPaths, &c).failed()) << zero;
    EXPECT_EQ(c.numThreads, 0) << zero;
  }
  for (double bad : {1.5, kNaN, kInf, -kInf}) {
    const SoInitError e = ResolveAlignmentInit(Custom({{"numThreads", N(bad)}}), kPaths, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << bad;
    EXPECT_EQ(e.key, "numThreads") << bad;
    EXPECT_NE(e.message.find("numThreads"), std::string::npos) << e.message;
  }
  // A wrongly typed value is an invalid option too.
  const SoInitError e = ResolveAlignmentInit(Custom({{"numThreads", S("2")}}), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(AlignmentInitResolve, ProviderIsTrimmedAndBlankIsCpu) {
  AlignmentEngineConfig c;
  ASSERT_FALSE(ResolveAlignmentInit(Custom({{"provider", S("  xnnpack,cpu ")}}), kPaths, &c).failed());
  EXPECT_EQ(c.provider, "xnnpack,cpu");
  ASSERT_FALSE(ResolveAlignmentInit(Custom({{"provider", S("   ")}}), kPaths, &c).failed());
  EXPECT_EQ(c.provider, "cpu");
  ASSERT_FALSE(ResolveAlignmentInit(Custom({{"provider", S("")}}), kPaths, &c).failed());
  EXPECT_EQ(c.provider, "cpu");
  const SoInitError e = ResolveAlignmentInit(Custom({{"provider", B(true)}}), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "provider");
}

TEST(AlignmentInitResolve, TheRowsAreThePublicOptions) {
  // numThreads and provider are the only scalar options of an alignment engine.
  EXPECT_EQ(std::size(kAlignmentInitRows), 2u);
}

TEST(AlignmentInitResolve, ModelTypeRules) {
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit(Opts({{"initMode", S("custom")}}), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  EXPECT_NE(e.message.find("wav2vec2"), std::string::npos) << e.message;
  e = ResolveAlignmentInit(Opts({{"initMode", S("custom")}, {"modelType", S("auto")}}), kPaths, &c);
  EXPECT_EQ(e.key, "modelType");
  e = ResolveAlignmentInit(Opts({{"initMode", S("custom")}, {"modelType", S("whisper")}}), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  EXPECT_NE(e.message.find("wav2vec2"), std::string::npos) << e.message;
  // The kind is case-insensitive and trimmed (the kind table parse).
  e = ResolveAlignmentInit(Opts({{"initMode", S("custom")}, {"modelType", S(" WAV2VEC2 ")}}), kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "wav2vec2");
  // An auto init names its kind with the (or auto) hint.
  ModelDir dir("some-pack", {"model.onnx", "vocab.json"});
  e = ResolveAlignmentInit(Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("whisper")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  EXPECT_NE(e.message.find("(or auto)"), std::string::npos) << e.message;
}

TEST(AlignmentInitResolve, InitModeRules) {
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit(Opts({{"initMode", S("other")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  // A custom init needs its paths.
  e = ResolveAlignmentInit(Custom(), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  // An auto init with paths but no modelDir has no folder to detect in.
  e = ResolveAlignmentInit({}, kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
}

TEST(AlignmentInitResolve, CustomMissingModelPathIsAnInvalidOptionWithTheSharedWording) {
  AlignmentEngineConfig c;
  const SoInitError e = ResolveAlignmentInit(Custom(), Opts({{"vocab", S("/m/vocab.json")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_EQ(e.message, "wav2vec2: missing required paths in modelPaths: model");
  // A blank value is dropped (the envelope rule): the model is missing then.
  EXPECT_EQ(ResolveAlignmentInit(Custom(), Opts({{"model", S("  ")}}), &c).kind, SoInitErrorKind::kInvalidOption);
}

TEST(AlignmentInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("wav2vec2-base-960h", {"model.onnx", "model.int8.onnx", "vocab.json"});
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_TRUE(c.hasModel);
  EXPECT_EQ(c.modelType, "wav2vec2");
  EXPECT_EQ(c.modelDir, dir.str());
  EXPECT_FALSE(c.modelPath.empty());
  EXPECT_NE(c.vocabPath.find("vocab.json"), std::string::npos) << c.vocabPath;
  // The quantization of the request reaches the detection on both platforms (and is echoed).
  e = ResolveAlignmentInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.modelPath.find("int8"), std::string::npos) << c.modelPath;
  EXPECT_EQ(c.quantization, "int8");
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveAlignmentInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.modelPath.empty());
}

TEST(AlignmentInitResolve, AutoInitFailuresAreDetectErrors) {
  AlignmentEngineConfig c;
  SoInitError e = ResolveAlignmentInit(Opts({{"modelDir", S("/no/such/alignment/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_FALSE(e.message.empty());
  ModelDir empty("empty-pack", {"readme.txt"});
  e = ResolveAlignmentInit(Opts({{"modelDir", S(empty.str().c_str())}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  // The option rows are checked before any model I/O: an invalid scalar wins over a missing folder.
  e = ResolveAlignmentInit(Opts({{"modelDir", S("/no/such/alignment/dir")}, {"numThreads", N(1.5)}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(AlignmentInitResolve, TheCodeRowNamesEveryKind) {
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kInvalidOption), "ALIGNMENT_INVALID_ARGUMENT");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kModel), "ALIGNMENT_INIT_FAILED");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kDetect), "ALIGNMENT_INIT_FAILED");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kLoad), "ALIGNMENT_INIT_FAILED");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kOutOfMemory), "ALIGNMENT_OUT_OF_MEMORY");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kProvider), "ALIGNMENT_PROVIDER_FAILED");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kBusy), "ALIGNMENT_INSTANCE_BUSY");
  EXPECT_STREQ(kAlignmentCodes.codeFor(SoInitErrorKind::kInstance), "ALIGNMENT_INSTANCE_NOT_FOUND");
}

TEST(AlignmentInitResolve, TheLoadErrorNamesOutOfMemoryProviderOrLoad) {
  sherpaonnx::AlignmentInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::AlignmentLoadError(r).kind, SoInitErrorKind::kLoad);
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::AlignmentLoadError(r).kind, SoInitErrorKind::kProvider);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::AlignmentLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r = {};
  EXPECT_FALSE(sherpaonnx::AlignmentLoadError(r).message.empty());
}

TEST(AlignmentEngineConfigInvariantsTest, ARejectedConfigNamesTheBrokenInvariant) {
  AlignmentEngineConfig c;
  std::string error;
  EXPECT_TRUE(sherpaonnx::AlignmentEngineConfigInvariants(c, &error)) << error;  // no model
  c.hasModel = true;
  EXPECT_FALSE(sherpaonnx::AlignmentEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("model path"), std::string::npos) << error;
  c.modelPath = "/m/model.onnx";
  EXPECT_TRUE(sherpaonnx::AlignmentEngineConfigInvariants(c, &error)) << error;
  c.numThreads = -1;
  EXPECT_FALSE(sherpaonnx::AlignmentEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads"), std::string::npos) << error;
  c.numThreads = 3;
  EXPECT_TRUE(sherpaonnx::AlignmentEngineConfigInvariants(c, &error)) << error;
}
