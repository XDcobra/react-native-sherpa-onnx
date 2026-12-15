// Host tests of the shared language identification init (one Resolve for the offline engine and
// its live overload): the defaults, the option rows, the init mode rules, the model kind rules, the
// model detection of an auto init (the quantization included), the custom path validation (a
// missing required path is an invalid option) and the error kinds (-> the language id code row).
// Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-language-id-init-defaults.h"
#include "sherpa-onnx-language-id-init.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::LanguageIdEngineConfig;
using sherpaonnx::kLanguageIdCodes;
using sherpaonnx::kLanguageIdInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveLanguageIdInit;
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
    root = fs::temp_directory_path() / ("slid_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kPaths = Opts({{"encoder", S("/m/enc.onnx")}, {"decoder", S("/m/dec.onnx")}});

}  // namespace

TEST(LanguageIdInitResolve, Defaults) {
  LanguageIdEngineConfig c;
  SoInitError e = ResolveLanguageIdInit(Custom("whisper"), kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "whisper");
  EXPECT_EQ(c.paths.encoder, "/m/enc.onnx");
  EXPECT_EQ(c.paths.decoder, "/m/dec.onnx");
  EXPECT_EQ(c.tailPaddings, -1);
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  ASSERT_EQ(c.detectedModels.size(), 1u);
  EXPECT_EQ(c.detectedModels[0].type, "whisper");
  EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
}

TEST(LanguageIdInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::LanguageIdInitDefaults::kTailPaddings, -1);
  EXPECT_EQ(sherpaonnx::LanguageIdInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::LanguageIdInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::LanguageIdInitDefaults::kDebug);
}

TEST(LanguageIdInitResolve, OptionRows) {
  LanguageIdEngineConfig c;
  SoInitError e = ResolveLanguageIdInit(
      Custom("whisper", {{"tailPaddings", N(300)}, {"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}),
      kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.tailPaddings, 300);
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  for (double below : {0.0, -2.0}) {
    ASSERT_FALSE(ResolveLanguageIdInit(Custom("whisper", {{"numThreads", N(below)}}), kPaths, &c).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  // tailPaddings: -1 is the engine default; zero is a value; below -1 takes the default.
  ASSERT_FALSE(ResolveLanguageIdInit(Custom("whisper", {{"tailPaddings", N(0)}}), kPaths, &c).failed());
  EXPECT_EQ(c.tailPaddings, 0);
  ASSERT_FALSE(ResolveLanguageIdInit(Custom("whisper", {{"tailPaddings", N(-7)}}), kPaths, &c).failed());
  EXPECT_EQ(c.tailPaddings, -1);
  ASSERT_FALSE(ResolveLanguageIdInit(Custom("whisper", {{"provider", S("   ")}}), kPaths, &c).failed());
  EXPECT_EQ(c.provider, "cpu");

  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"not whole", Custom("whisper", {{"numThreads", N(1.5)}}), "numThreads"},
      {"tail not whole", Custom("whisper", {{"tailPaddings", N(0.5)}}), "tailPaddings"},
      {"outside int32", Custom("whisper", {{"numThreads", N(3e10)}}), "numThreads"},
      {"NaN", Custom("whisper", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("whisper", {{"tailPaddings", N(kInf)}}), "tailPaddings"},
      {"wrong type", Custom("whisper", {{"debug", S("yes")}}), "debug"},
      {"provider type", Custom("whisper", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("whisper", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    e = ResolveLanguageIdInit(b.options, kPaths, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kLanguageIdCodes.codeFor(e.kind), "LANGUAGE_ID_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveLanguageIdInit(Custom("whisper", {{"numThreads", N(1.5)}}), kPaths, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
}

TEST(LanguageIdInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kLanguageIdInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"tailPaddings", "numThreads", "provider", "debug"}));
}

TEST(LanguageIdInitResolve, CustomInitRules) {
  LanguageIdEngineConfig c;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveLanguageIdInit(Custom(type), kPaths, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveLanguageIdInit(Custom("spleeter"), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be whisper");
  e = ResolveLanguageIdInit(Custom("whisper"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveLanguageIdInit(Custom("whisper"), Opts({{"encoder", S("  ")}, {"decoder", S("/d")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  // A missing required path is an invalid option, with the shared message.
  e = ResolveLanguageIdInit(Custom("whisper"), Opts({{"encoder", S("/e")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(e.kind), "LANGUAGE_ID_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "whisper: missing required paths in modelPaths: decoder");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveLanguageIdInit(Custom(" Whisper "), Opts({{"encoder", S(" /e ")}, {"decoder", S("/d")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "whisper");
  EXPECT_EQ(c.paths.encoder, "/e");
}

TEST(LanguageIdInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("whisper-tiny-pack", {"tiny-encoder.onnx", "tiny-decoder.onnx", "tiny-encoder.int8.onnx",
                                      "tiny-decoder.int8.onnx"});
  LanguageIdEngineConfig c;
  SoInitError e = ResolveLanguageIdInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "whisper");
  EXPECT_FALSE(c.paths.encoder.empty());
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveLanguageIdInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.encoder.find("int8"), std::string::npos) << c.paths.encoder;
  EXPECT_NE(c.paths.decoder.find("int8"), std::string::npos) << c.paths.decoder;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveLanguageIdInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.encoder.empty());
  EXPECT_FALSE(c.paths.decoder.empty());
}

TEST(LanguageIdInitResolve, AutoInitRules) {
  LanguageIdEngineConfig c;
  SoInitError e = ResolveLanguageIdInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveLanguageIdInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveLanguageIdInit(Opts({{"modelDir", S("/no/such/slid/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  e = ResolveLanguageIdInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveLanguageIdInit(Opts({{"modelDir", S("/no/such/slid/dir")}, {"modelType", S("spleeter")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be whisper (or auto)");
  // The option rows run before the model I/O.
  e = ResolveLanguageIdInit(Opts({{"modelDir", S("/no/such/slid/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  // A directory without the encoder / decoder pair is a detect failure, not a silent load.
  ModelDir none("whisper-empty", {"readme.txt"});
  e = ResolveLanguageIdInit(Opts({{"modelDir", S(none.str().c_str())}, {"modelType", S(" WHISPER ")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
}

TEST(LanguageIdInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kInvalidOption), "LANGUAGE_ID_INVALID_ARGUMENT");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kModel), "LANGUAGE_ID_INIT_FAILED");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kDetect), "LANGUAGE_ID_INIT_FAILED");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kLoad), "LANGUAGE_ID_INIT_FAILED");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kOutOfMemory), "LANGUAGE_ID_OUT_OF_MEMORY");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kProvider), "LANGUAGE_ID_PROVIDER_FAILED");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kBusy), "LANGUAGE_ID_INSTANCE_BUSY");
  EXPECT_STREQ(kLanguageIdCodes.codeFor(SoInitErrorKind::kInstance), "LANGUAGE_ID_INSTANCE_NOT_FOUND");
}

TEST(LanguageIdInitResolve, LoadErrorKinds) {
  sherpaonnx::SlidInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::LanguageIdLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::LanguageIdLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::LanguageIdLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::LanguageIdLoadError(r).message, "Language identification engine load failed");
}
