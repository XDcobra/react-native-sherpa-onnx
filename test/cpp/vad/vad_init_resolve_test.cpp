// Host tests of the shared VAD init: the defaults, the option rows, the init mode rules, the
// model detection of an auto init (the quantization included), the custom path validation and
// the error kinds (-> the VAD code row). Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-vad-init-defaults.h"
#include "sherpa-onnx-vad-init.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::kVadCodes;
using sherpaonnx::kVadInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveVadInit;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::VadEngineConfig;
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
    root = fs::temp_directory_path() / ("vad_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kModelPath = Opts({{"model", S("/m/x.onnx")}});

}  // namespace

TEST(VadInitResolve, DefaultsOfTheModelType) {
  struct Row {
    const char* type;
    int32_t window;
  };
  for (const Row& r : {Row{"silero_vad", 512}, Row{"ten_vad", 256}}) {
    VadEngineConfig c;
    const SoInitError e = ResolveVadInit(Custom(r.type), kModelPath, &c);
    ASSERT_FALSE(e.failed()) << e.message;
    EXPECT_EQ(c.modelType, r.type);
    EXPECT_EQ(c.modelPath, "/m/x.onnx");
    EXPECT_EQ(c.sampleRate, 16000);
    EXPECT_EQ(c.numThreads, 1);
    EXPECT_EQ(c.provider, "cpu");
    EXPECT_FALSE(c.debug);
    EXPECT_FLOAT_EQ(c.scoreThreshold, 0.5f);
    EXPECT_EQ(c.minSpeechDurationMs, 250);
    EXPECT_EQ(c.minSilenceDurationMs, 250);
    EXPECT_EQ(c.maxSpeechDurationMs, 5000);
    EXPECT_EQ(c.windowSize, r.window);
    EXPECT_FLOAT_EQ(c.bufferSizeSeconds, 30.f);
  }
}

TEST(VadInitResolve, OptionRows) {
  struct Row {
    const char* name;
    OptionMap options;
    std::function<void(const VadEngineConfig&)> check;  // null: an invalid option naming `key`
    const char* key;
  };
  const std::vector<Row> rows = {
      {"set values",
       Custom("silero_vad", {{"sampleRate", N(8000)}, {"numThreads", N(2)}, {"provider", S(" nnapi ")},
                             {"debug", B(true)}, {"scoreThreshold", N(0.25)}, {"minSpeechDurationMs", N(100)},
                             {"minSilenceDurationMs", N(300)}, {"maxSpeechDurationMs", N(1400)},
                             {"windowSize", N(1024)}}),
       [](const VadEngineConfig& c) {
         EXPECT_EQ(c.sampleRate, 8000);
         EXPECT_EQ(c.numThreads, 2);
         EXPECT_EQ(c.provider, "nnapi");
         EXPECT_TRUE(c.debug);
         EXPECT_FLOAT_EQ(c.scoreThreshold, 0.25f);
         EXPECT_EQ(c.minSpeechDurationMs, 100);
         EXPECT_EQ(c.minSilenceDurationMs, 300);
         EXPECT_EQ(c.maxSpeechDurationMs, 1400);
         EXPECT_EQ(c.windowSize, 1024);
       },
       ""},
      {"counts below 1 take the default",
       Custom("ten_vad", {{"numThreads", N(0)}, {"sampleRate", N(-1)}, {"windowSize", N(0)}}),
       [](const VadEngineConfig& c) {
         EXPECT_EQ(c.numThreads, 1);
         EXPECT_EQ(c.sampleRate, 16000);
         EXPECT_EQ(c.windowSize, 256);  // the deferred default of the model kind
       },
       ""},
      {"zero durations and threshold are kept",
       Custom("silero_vad", {{"scoreThreshold", N(0)}, {"minSpeechDurationMs", N(0)}, {"maxSpeechDurationMs", N(0)}}),
       [](const VadEngineConfig& c) {
         EXPECT_FLOAT_EQ(c.scoreThreshold, 0.f);
         EXPECT_EQ(c.minSpeechDurationMs, 0);
         EXPECT_EQ(c.maxSpeechDurationMs, 0);
       },
       ""},
      {"blank provider is the default", Custom("silero_vad", {{"provider", S("   ")}}),
       [](const VadEngineConfig& c) { EXPECT_EQ(c.provider, "cpu"); }, ""},
      // The older bridge names are not options any more (unknown keys are ignored).
      {"old names are ignored", Custom("silero_vad", {{"threshold", N(-3)}, {"maxSpeechDurationS", S("x")}}),
       [](const VadEngineConfig& c) {
         EXPECT_FLOAT_EQ(c.scoreThreshold, 0.5f);
         EXPECT_EQ(c.maxSpeechDurationMs, 5000);
       },
       ""},
      {"not whole", Custom("silero_vad", {{"numThreads", N(1.5)}}), nullptr, "numThreads"},
      {"not whole ms", Custom("silero_vad", {{"maxSpeechDurationMs", N(1400.4)}}), nullptr, "maxSpeechDurationMs"},
      {"window not whole", Custom("silero_vad", {{"windowSize", N(511.5)}}), nullptr, "windowSize"},
      {"outside int32", Custom("silero_vad", {{"sampleRate", N(3e10)}}), nullptr, "sampleRate"},
      {"NaN", Custom("silero_vad", {{"scoreThreshold", N(kNaN)}}), nullptr, "scoreThreshold"},
      {"infinity", Custom("silero_vad", {{"windowSize", N(kInf)}}), nullptr, "windowSize"},
      {"negative threshold", Custom("silero_vad", {{"scoreThreshold", N(-0.1)}}), nullptr, "scoreThreshold"},
      {"negative duration", Custom("silero_vad", {{"minSilenceDurationMs", N(-1)}}), nullptr, "minSilenceDurationMs"},
      {"wrong type", Custom("silero_vad", {{"debug", S("yes")}}), nullptr, "debug"},
      {"unsupported", Custom("silero_vad", {{"provider", OptionValue::Unsupported()}}), nullptr, "provider"},
  };
  for (const Row& r : rows) {
    VadEngineConfig c;
    const SoInitError e = ResolveVadInit(r.options, kModelPath, &c);
    if (r.check) {
      ASSERT_FALSE(e.failed()) << r.name << ": " << e.message;
      r.check(c);
      continue;
    }
    ASSERT_TRUE(e.failed()) << r.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << r.name;
    EXPECT_STREQ(kVadCodes.codeFor(e.kind), "VAD_INVALID_ARGUMENT") << r.name;
    EXPECT_EQ(e.key, r.key) << r.name;
    EXPECT_NE(e.message.find(std::string("'") + r.key + "'"), std::string::npos) << r.name << ": " << e.message;
  }
}

TEST(VadInitResolve, OneMessagePerCondition) {
  VadEngineConfig c;
  EXPECT_EQ(ResolveVadInit(Custom("silero_vad", {{"numThreads", N(1.5)}}), kModelPath, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
  EXPECT_EQ(ResolveVadInit(Custom("silero_vad", {{"scoreThreshold", N(kNaN)}}), kModelPath, &c).message,
            "option 'scoreThreshold' must be a finite number");
  EXPECT_EQ(ResolveVadInit(Custom("silero_vad", {{"maxSpeechDurationMs", N(-5)}}), kModelPath, &c).message,
            "option 'maxSpeechDurationMs' must not be negative");
  EXPECT_EQ(ResolveVadInit(Custom("silero_vad", {{"debug", N(1)}}), kModelPath, &c).message,
            "option 'debug' must be a boolean");
}

TEST(VadInitResolve, TheRowKeysAreThePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kVadInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug", "sampleRate", "scoreThreshold",
                                            "minSpeechDurationMs", "minSilenceDurationMs", "maxSpeechDurationMs",
                                            "windowSize"}));
}

TEST(VadInitResolve, CustomInitRules) {
  VadEngineConfig c;
  // A concrete modelType is required; "auto" and blank are not.
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveVadInit(Custom(type), kModelPath, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  // The accepted kinds in the message come from the model kind table.
  SoInitError e = ResolveVadInit(Custom("whisper"), kModelPath, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be silero_vad or ten_vad");
  // Paths are required (an invalid option; a blank path is dropped, so none is left); a missing
  // model path among others is an invalid option too (as the TS validation), with the shared message.
  e = ResolveVadInit(Custom("silero_vad"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveVadInit(Custom("silero_vad"), Opts({{"model", S("   ")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  e = ResolveVadInit(Custom("silero_vad"), Opts({{"tokens", S("/t")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kVadCodes.codeFor(e.kind), "VAD_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "Silero VAD: missing required paths in modelPaths: model");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveVadInit(Custom(" TEN_VAD "), Opts({{"model", S(" /m/t.onnx ")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ten_vad");
  EXPECT_EQ(c.modelPath, "/m/t.onnx");
  EXPECT_EQ(c.windowSize, 256);
}

TEST(VadInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("silero_vad", {"silero_vad.onnx", "silero_vad.int8.onnx"});
  VadEngineConfig c;
  SoInitError e = ResolveVadInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "silero_vad");
  EXPECT_FALSE(c.modelPath.empty());
  EXPECT_EQ(c.windowSize, 512);
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveVadInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.modelPath.find("int8"), std::string::npos) << c.modelPath;
  e = ResolveVadInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  // A variant the pack does not have falls back to the file it has.
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.modelPath.empty());
  ModelDir empty("silero_vad", {"readme.txt"});
  e = ResolveVadInit(Opts({{"modelDir", S(empty.str().c_str())}, {"quantization", S("int8")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_STREQ(kVadCodes.codeFor(e.kind), "VAD_INIT_FAILED");
}

TEST(VadInitResolve, AutoInitRules) {
  VadEngineConfig c;
  SoInitError e = ResolveVadInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveVadInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveVadInit(Opts({{"modelDir", S("/no/such/vad/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  // An unknown init mode is not read as auto.
  e = ResolveVadInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  // An unknown model type is an invalid option before any directory is read.
  e = ResolveVadInit(Opts({{"modelDir", S("/no/such/vad/dir")}, {"modelType", S("whisper")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be silero_vad or ten_vad (or auto)");
  // An explicit model type picks the matching file; trimmed and case-insensitive.
  ModelDir ten("ten_vad", {"ten-vad.onnx"});
  e = ResolveVadInit(Opts({{"modelDir", S(ten.str().c_str())}, {"modelType", S(" TEN_VAD ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ten_vad");
  EXPECT_EQ(c.windowSize, 256);
  // The option rows run before the model I/O: an invalid option wins over a missing directory.
  e = ResolveVadInit(Opts({{"modelDir", S("/no/such/vad/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(VadInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kInvalidOption), "VAD_INVALID_ARGUMENT");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kModel), "VAD_INIT_FAILED");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kDetect), "VAD_INIT_FAILED");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kLoad), "VAD_INIT_FAILED");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kOutOfMemory), "VAD_OUT_OF_MEMORY");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kProvider), "VAD_PROVIDER_FAILED");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kBusy), "VAD_INSTANCE_BUSY");
  EXPECT_STREQ(kVadCodes.codeFor(SoInitErrorKind::kInstance), "VAD_INSTANCE_NOT_FOUND");
}
