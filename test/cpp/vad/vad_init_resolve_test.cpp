// Host tests of the shared VAD init: the defaults, the scalar rules, the init mode rules, the
// model detection of an auto init (the quantization included) and the custom path validation.
// Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-vad-init-defaults.h"
#include "sherpa-onnx-vad-init.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace sherpaonnx;
namespace fs = std::filesystem;

namespace {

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

bool Resolve(const OptionMap& options, const OptionMap& paths, VadInitResolved* out, std::string* err) {
  return ResolveVadInit(options, paths, out, err);
}

}  // namespace

TEST(VadInitResolve, DefaultsOfTheModelType) {
  struct Row {
    const char* type;
    int32_t window;
  };
  for (const Row& r : {Row{"silero_vad", 512}, Row{"ten_vad", 256}}) {
    VadInitResolved out;
    std::string err;
    ASSERT_TRUE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S(r.type)}}),
                        Opts({{"model", S("/m/x.onnx")}}), &out, &err))
        << err;
    const VadEngineConfig& c = out.config;
    EXPECT_EQ(c.modelType, r.type);
    EXPECT_EQ(c.modelPath, "/m/x.onnx");
    EXPECT_EQ(c.sampleRate, 16000);
    EXPECT_EQ(c.numThreads, 1);
    EXPECT_EQ(c.provider, "cpu");
    EXPECT_FALSE(c.debug);
    EXPECT_DOUBLE_EQ(c.scoreThreshold, 0.5);
    EXPECT_EQ(c.minSpeechDurationMs, 250);
    EXPECT_EQ(c.minSilenceDurationMs, 250);
    EXPECT_EQ(c.maxSpeechDurationMs, 5000);
    EXPECT_EQ(c.windowSize, r.window);
    EXPECT_FLOAT_EQ(c.bufferSizeSeconds, 30.f);
  }
}

TEST(VadInitResolve, ScalarTable) {
  struct Row {
    const char* name;
    OptionMap options;  // merged over a custom silero request
    bool ok;
    std::function<void(const VadEngineConfig&)> check;
  };
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::vector<Row> rows = {
      {"trim provider", Opts({{"provider", S("  coreml ")}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.provider, "coreml"); }},
      {"blank provider", Opts({{"provider", S("   ")}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.provider, "cpu"); }},
      {"numThreads 1.5 is an error", Opts({{"numThreads", N(1.5)}}), false, nullptr},
      {"numThreads 0 is the default", Opts({{"numThreads", N(0)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.numThreads, 1); }},
      {"numThreads -1 is the default", Opts({{"numThreads", N(-1)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.numThreads, 1); }},
      {"numThreads 3", Opts({{"numThreads", N(3)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.numThreads, 3); }},
      {"sampleRate 16000.5 is an error", Opts({{"sampleRate", N(16000.5)}}), false, nullptr},
      {"sampleRate 0.7 is an error, not 1", Opts({{"sampleRate", N(0.7)}}), false, nullptr},
      {"sampleRate 0 is the default", Opts({{"sampleRate", N(0)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.sampleRate, 16000); }},
      {"sampleRate 8000", Opts({{"sampleRate", N(8000)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.sampleRate, 8000); }},
      {"windowSize 511.5 is an error", Opts({{"windowSize", N(511.5)}}), false, nullptr},
      {"windowSize 0 is the model default", Opts({{"windowSize", N(0)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.windowSize, 512); }},
      {"windowSize 1024", Opts({{"windowSize", N(1024)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.windowSize, 1024); }},
      {"maxSpeechDurationS 1.4 -> 1400 ms", Opts({{"maxSpeechDurationS", N(1.4)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.maxSpeechDurationMs, 1400); }},
      {"maxSpeechDurationS 1.9 -> 1900 ms (no truncation)", Opts({{"maxSpeechDurationS", N(1.9)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.maxSpeechDurationMs, 1900); }},
      {"maxSpeechDurationS -2 is the default", Opts({{"maxSpeechDurationS", N(-2)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.maxSpeechDurationMs, 5000); }},
      {"maxSpeechDurationS NaN is the default", Opts({{"maxSpeechDurationS", N(nan)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.maxSpeechDurationMs, 5000); }},
      {"maxSpeechDurationS beyond 32 bits", Opts({{"maxSpeechDurationS", N(1e12)}}), false, nullptr},
      {"threshold -0.1 clamps to 0", Opts({{"threshold", N(-0.1)}}), true,
       [](const VadEngineConfig& c) { EXPECT_DOUBLE_EQ(c.scoreThreshold, 0.0); }},
      {"threshold 0.8", Opts({{"threshold", N(0.8)}}), true,
       [](const VadEngineConfig& c) { EXPECT_NEAR(c.scoreThreshold, 0.8, 1e-6); }},
      {"speechDurationMs is the alias", Opts({{"speechDurationMs", N(120)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.minSpeechDurationMs, 120); }},
      {"minSpeechDurationMs wins over the alias", Opts({{"speechDurationMs", N(120)}, {"minSpeechDurationMs", N(90)}}),
       true, [](const VadEngineConfig& c) { EXPECT_EQ(c.minSpeechDurationMs, 90); }},
      {"minSpeechDurationMs 0 is kept", Opts({{"minSpeechDurationMs", N(0)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.minSpeechDurationMs, 0); }},
      {"silenceDurationMs 100", Opts({{"silenceDurationMs", N(100)}}), true,
       [](const VadEngineConfig& c) { EXPECT_EQ(c.minSilenceDurationMs, 100); }},
      {"silenceDurationMs 1.5 is an error", Opts({{"silenceDurationMs", N(1.5)}}), false, nullptr},
      {"debug", Opts({{"debug", B(true)}}), true, [](const VadEngineConfig& c) { EXPECT_TRUE(c.debug); }},
      {"wrong type names the key", Opts({{"threshold", S("0.5")}}), false, nullptr},
      {"unsupported value names the key", Opts({{"windowSize", OptionValue::Unsupported()}}), false, nullptr},
  };
  for (const Row& r : rows) {
    OptionMap options = Opts({{"initMode", S("custom")}, {"modelType", S("silero_vad")}});
    for (const auto& kv : r.options) options[kv.first] = kv.second;
    VadInitResolved out;
    std::string err;
    const bool ok = Resolve(options, Opts({{"model", S("/m/x.onnx")}}), &out, &err);
    ASSERT_EQ(ok, r.ok) << r.name << ": " << err;
    if (r.ok) {
      r.check(out.config);
    } else {
      const std::string key = r.options.begin()->first;
      EXPECT_NE(err.find("'" + key + "'"), std::string::npos) << r.name << ": " << err;
    }
  }
}

TEST(VadInitResolve, CustomInitRules) {
  VadInitResolved out;
  std::string err;
  // A concrete modelType is required; "auto" and blank are not.
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S(type)}}), Opts({{"model", S("/m")}}), &out, &err))
        << type;
    EXPECT_NE(err.find("concrete modelType"), std::string::npos) << err;
  }
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}}), Opts({{"model", S("/m")}}), &out, &err));
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S("whisper")}}), Opts({{"model", S("/m")}}), &out, &err));
  EXPECT_NE(err.find("silero_vad or ten_vad"), std::string::npos) << err;
  // Paths are required, and a blank one counts as missing, through the shared message.
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S("silero_vad")}}), {}, &out, &err));
  EXPECT_NE(err.find("modelPaths"), std::string::npos) << err;
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S("silero_vad")}}), Opts({{"model", S("   ")}}),
                       &out, &err));
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S("silero_vad")}}), Opts({{"tokens", S("/t")}}),
                       &out, &err));
  EXPECT_EQ(err, "VAD Silero VAD: missing required paths in custom: model");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  ASSERT_TRUE(Resolve(Opts({{"initMode", S("custom")}, {"modelType", S(" TEN_VAD ")}}), Opts({{"model", S(" /m/t.onnx ")}}),
                      &out, &err))
      << err;
  EXPECT_EQ(out.config.modelType, "ten_vad");
  EXPECT_EQ(out.config.modelPath, "/m/t.onnx");
  EXPECT_EQ(out.config.windowSize, 256);
}

TEST(VadInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("silero_vad", {"silero_vad.onnx", "silero_vad.int8.onnx"});
  VadInitResolved out;
  std::string err;
  ASSERT_TRUE(Resolve(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &out, &err)) << err;
  EXPECT_EQ(out.config.modelType, "silero_vad");
  EXPECT_FALSE(out.config.modelPath.empty());
  // The quantization of the request reaches the detection (the iOS bridge dropped it before).
  ASSERT_TRUE(Resolve(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &out, &err)) << err;
  EXPECT_NE(out.config.modelPath.find("int8"), std::string::npos) << out.config.modelPath;
  EXPECT_FALSE(Resolve(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &out, &err));
  EXPECT_NE(err.find("quantization"), std::string::npos) << err;
}

TEST(VadInitResolve, AutoInitRules) {
  VadInitResolved out;
  std::string err;
  EXPECT_FALSE(Resolve({}, {}, &out, &err));
  EXPECT_EQ(err, "auto init requires modelDir");
  EXPECT_FALSE(Resolve(Opts({{"modelDir", S("   ")}}), {}, &out, &err));
  EXPECT_EQ(err, "auto init requires modelDir");
  EXPECT_FALSE(Resolve(Opts({{"modelDir", S("/no/such/vad/dir")}}), {}, &out, &err));
  EXPECT_NE(err.find("does not exist"), std::string::npos) << err;
  // An unknown init mode is not read as auto.
  EXPECT_FALSE(Resolve(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &out, &err));
  EXPECT_NE(err.find("initMode"), std::string::npos) << err;
  // An explicit model type picks the matching file; trimmed and case-insensitive.
  ModelDir ten("ten_vad", {"ten-vad.onnx"});
  ASSERT_TRUE(Resolve(Opts({{"modelDir", S(ten.str().c_str())}, {"modelType", S(" TEN_VAD ")}}), {}, &out, &err)) << err;
  EXPECT_EQ(out.config.modelType, "ten_vad");
  EXPECT_EQ(out.config.windowSize, 256);
  // The options are read (typed) before the model is looked at: a wrongly typed option wins over
  // a missing directory.
  EXPECT_FALSE(Resolve(Opts({{"modelDir", S("/no/such/vad/dir")}, {"numThreads", S("two")}}), {}, &out, &err));
  EXPECT_NE(err.find("'numThreads'"), std::string::npos) << err;
}
