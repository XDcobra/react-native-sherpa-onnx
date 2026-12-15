// Host tests of the shared separation init (one Resolve for the offline engine and its live overload): the
// defaults, the option rows, the init mode rules, the model kind rules, the model detection of an
// auto init (the quantization included), the custom path validation (a missing required path is an
// invalid option) and the error kinds (-> the separation code row). Compiled with the model
// detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-separation-init-defaults.h"
#include "sherpa-onnx-separation-init.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::SeparationEngineConfig;
using sherpaonnx::kSeparationCodes;
using sherpaonnx::kSeparationInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveSeparationInit;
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
    root = fs::temp_directory_path() / ("sep_init_resolve_" + std::to_string(std::rand()));
    fs::create_directories(root / name);
    root /= name;
    for (const auto& f : files) std::ofstream(root / f) << "x";
  }
  ~ModelDir() { fs::remove_all(root.parent_path()); }
  std::string str() const { return root.string(); }
};

OptionMap Custom(const char* type, std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["initMode"] = S("custom");
  m["modelType"] = S(type);
  return m;
}
const OptionMap kUvrPath = Opts({{"model", S("/m/uvr.onnx")}});
const OptionMap kSpleeterPaths = Opts({{"vocals", S("/m/vocals.onnx")}, {"accompaniment", S("/m/acc.onnx")}});

}  // namespace

TEST(SeparationInitResolve, DefaultsOfEveryKind) {
  SeparationEngineConfig c;
  SoInitError e = ResolveSeparationInit(Custom("uvr"), kUvrPath, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "uvr");
  EXPECT_EQ(c.paths.model, "/m/uvr.onnx");
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  ASSERT_EQ(c.detectedModels.size(), 1u);
  EXPECT_EQ(c.detectedModels[0].type, "uvr");
  EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
  e = ResolveSeparationInit(Custom("spleeter"), kSpleeterPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "spleeter");
  EXPECT_EQ(c.paths.vocals, "/m/vocals.onnx");
  EXPECT_EQ(c.paths.accompaniment, "/m/acc.onnx");
}

TEST(SeparationInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::SeparationInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::SeparationInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::SeparationInitDefaults::kDebug);
}

TEST(SeparationInitResolve, OptionRows) {
  SeparationEngineConfig c;
  SoInitError e = ResolveSeparationInit(
      Custom("uvr", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}), kUvrPath, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  for (double below : {0.0, -2.0}) {
    ASSERT_FALSE(ResolveSeparationInit(Custom("uvr", {{"numThreads", N(below)}}), kUvrPath, &c).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  ASSERT_FALSE(ResolveSeparationInit(Custom("uvr", {{"provider", S("   ")}}), kUvrPath, &c).failed());
  EXPECT_EQ(c.provider, "cpu");

  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"not whole", Custom("uvr", {{"numThreads", N(1.5)}}), "numThreads"},
      {"outside int32", Custom("uvr", {{"numThreads", N(3e10)}}), "numThreads"},
      {"NaN", Custom("uvr", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("uvr", {{"numThreads", N(kInf)}}), "numThreads"},
      {"wrong type", Custom("uvr", {{"debug", S("yes")}}), "debug"},
      {"provider type", Custom("uvr", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("uvr", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    e = ResolveSeparationInit(b.options, kUvrPath, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kSeparationCodes.codeFor(e.kind), "SEPARATION_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveSeparationInit(Custom("uvr", {{"numThreads", N(1.5)}}), kUvrPath, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
}

TEST(SeparationInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kSeparationInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug"}));
}

TEST(SeparationInitResolve, CustomInitRules) {
  SeparationEngineConfig c;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveSeparationInit(Custom(type), kUvrPath, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveSeparationInit(Custom("whisper"), kUvrPath, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be spleeter or uvr");
  e = ResolveSeparationInit(Custom("uvr"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveSeparationInit(Custom("uvr"), Opts({{"model", S("  ")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  // A missing required path among others is an invalid option too, with the shared message.
  e = ResolveSeparationInit(Custom("spleeter"), Opts({{"vocals", S("/v")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSeparationCodes.codeFor(e.kind), "SEPARATION_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "Spleeter: missing required paths in modelPaths: accompaniment");
  e = ResolveSeparationInit(Custom("uvr"), Opts({{"vocals", S("/v")}}), &c);
  EXPECT_EQ(e.message, "UVR: missing required paths in modelPaths: model");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveSeparationInit(Custom(" UVR "), Opts({{"model", S(" /m/u.onnx ")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "uvr");
  EXPECT_EQ(c.paths.model, "/m/u.onnx");
}

TEST(SeparationInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("spleeter-pack", {"vocals.onnx", "accompaniment.onnx", "vocals.fp16.onnx", "accompaniment.fp16.onnx"});
  SeparationEngineConfig c;
  SoInitError e = ResolveSeparationInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "spleeter");
  EXPECT_FALSE(c.paths.vocals.empty());
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveSeparationInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" fp16 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.vocals.find("fp16"), std::string::npos) << c.paths.vocals;
  EXPECT_NE(c.paths.accompaniment.find("fp16"), std::string::npos) << c.paths.accompaniment;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveSeparationInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("int8")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.vocals.empty());
}

TEST(SeparationInitResolve, AutoInitRules) {
  SeparationEngineConfig c;
  SoInitError e = ResolveSeparationInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveSeparationInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveSeparationInit(Opts({{"modelDir", S("/no/such/sep/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  e = ResolveSeparationInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveSeparationInit(Opts({{"modelDir", S("/no/such/sep/dir")}, {"modelType", S("whisper")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be spleeter or uvr (or auto)");
  // The option rows run before the model I/O.
  e = ResolveSeparationInit(Opts({{"modelDir", S("/no/such/sep/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  // An explicit model type picks the matching layout; trimmed and case-insensitive.
  ModelDir uvr("UVR-pack", {"UVR-MDX-NET-test.onnx"});
  e = ResolveSeparationInit(Opts({{"modelDir", S(uvr.str().c_str())}, {"modelType", S(" UVR ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "uvr");
  // A pack of another kind than the requested one is a detect failure, not a silent load.
  e = ResolveSeparationInit(Opts({{"modelDir", S(uvr.str().c_str())}, {"modelType", S("spleeter")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
}

TEST(SeparationInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kInvalidOption), "SEPARATION_INVALID_ARGUMENT");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kModel), "SEPARATION_INIT_FAILED");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kDetect), "SEPARATION_INIT_FAILED");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kLoad), "SEPARATION_INIT_FAILED");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kOutOfMemory), "SEPARATION_OUT_OF_MEMORY");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kProvider), "SEPARATION_PROVIDER_FAILED");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kBusy), "SEPARATION_INSTANCE_BUSY");
  EXPECT_STREQ(kSeparationCodes.codeFor(SoInitErrorKind::kInstance), "SEPARATION_INSTANCE_NOT_FOUND");
}

TEST(SeparationInitResolve, LoadErrorKinds) {
  sherpaonnx::SeparationInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::SeparationLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::SeparationLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::SeparationLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::SeparationLoadError(r).message, "Separation engine load failed");
}
