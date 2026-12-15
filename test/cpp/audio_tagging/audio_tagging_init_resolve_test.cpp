// Host tests of the shared audio tagging init (one Resolve for the offline engine and its live
// overload): the defaults, the option rows (topK included), the init mode rules, the model kind
// rules (no silent kind), the model detection of an auto init (the quantization included), the
// custom path validation (a missing required path is an invalid option) and the error kinds
// (-> the audio tagging code row). Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-audio-tagging-init-defaults.h"
#include "sherpa-onnx-audio-tagging-init.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::AudioTaggingEngineConfig;
using sherpaonnx::kAudioTaggingCodes;
using sherpaonnx::kAudioTaggingInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveAudioTaggingInit;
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
    root = fs::temp_directory_path() / ("at_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kPaths = Opts({{"model", S("/m/ced.onnx")}, {"labels", S("/m/labels.csv")}});

}  // namespace

TEST(AudioTaggingInitResolve, Defaults) {
  AudioTaggingEngineConfig c;
  SoInitError e = ResolveAudioTaggingInit(Custom("ced"), kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ced");
  EXPECT_EQ(c.paths.model, "/m/ced.onnx");
  EXPECT_EQ(c.paths.labels, "/m/labels.csv");
  EXPECT_EQ(c.topK, 5);
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  ASSERT_EQ(c.detectedModels.size(), 1u);
  EXPECT_EQ(c.detectedModels[0].type, "ced");
  EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
  e = ResolveAudioTaggingInit(Custom("zipformer"), kPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "zipformer");
}

TEST(AudioTaggingInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::AudioTaggingInitDefaults::kTopK, 5);
  EXPECT_EQ(sherpaonnx::AudioTaggingInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::AudioTaggingInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::AudioTaggingInitDefaults::kDebug);
}

TEST(AudioTaggingInitResolve, OptionRows) {
  AudioTaggingEngineConfig c;
  SoInitError e = ResolveAudioTaggingInit(
      Custom("ced", {{"topK", N(12)}, {"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}), kPaths,
      &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.topK, 12);
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  // Counts below their minimum take the default (topK >= 1, numThreads >= 1).
  for (double below : {0.0, -3.0}) {
    ASSERT_FALSE(ResolveAudioTaggingInit(Custom("ced", {{"topK", N(below)}}), kPaths, &c).failed());
    EXPECT_EQ(c.topK, 5);
    ASSERT_FALSE(ResolveAudioTaggingInit(Custom("ced", {{"numThreads", N(below)}}), kPaths, &c).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  ASSERT_FALSE(ResolveAudioTaggingInit(Custom("ced", {{"provider", S("   ")}}), kPaths, &c).failed());
  EXPECT_EQ(c.provider, "cpu");

  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"not whole", Custom("ced", {{"numThreads", N(1.5)}}), "numThreads"},
      {"topK not whole", Custom("ced", {{"topK", N(2.5)}}), "topK"},
      {"outside int32", Custom("ced", {{"topK", N(3e10)}}), "topK"},
      {"NaN", Custom("ced", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("ced", {{"topK", N(kInf)}}), "topK"},
      {"wrong type", Custom("ced", {{"debug", S("yes")}}), "debug"},
      {"provider type", Custom("ced", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("ced", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    e = ResolveAudioTaggingInit(b.options, kPaths, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kAudioTaggingCodes.codeFor(e.kind), "AUDIO_TAGGING_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveAudioTaggingInit(Custom("ced", {{"topK", N(2.5)}}), kPaths, &c).message,
            "option 'topK' must be a whole number in the 32-bit range");
}

TEST(AudioTaggingInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kAudioTaggingInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"topK", "numThreads", "provider", "debug"}));
}

TEST(AudioTaggingInitResolve, CustomInitRules) {
  AudioTaggingEngineConfig c;
  // No silent kind: a custom init needs a concrete type (no "ced" fallback).
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveAudioTaggingInit(Custom(type), kPaths, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveAudioTaggingInit(Custom("spleeter"), kPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be zipformer or ced");
  e = ResolveAudioTaggingInit(Custom("ced"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveAudioTaggingInit(Custom("ced"), Opts({{"model", S("  ")}, {"labels", S("/l")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  // A missing required path is an invalid option, with the shared message.
  e = ResolveAudioTaggingInit(Custom("zipformer"), Opts({{"model", S("/m")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(e.kind), "AUDIO_TAGGING_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "zipformer: missing required paths in modelPaths: labels");
  e = ResolveAudioTaggingInit(Custom(" CED "), Opts({{"model", S(" /m ")}, {"labels", S("/l")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ced");
  EXPECT_EQ(c.paths.model, "/m");
}

TEST(AudioTaggingInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("sherpa-onnx-ced-tiny-audio-tagging", {"model.onnx", "model.int8.onnx", "class_labels_indices.csv"});
  AudioTaggingEngineConfig c;
  SoInitError e = ResolveAudioTaggingInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ced");
  EXPECT_FALSE(c.paths.model.empty());
  EXPECT_FALSE(c.paths.labels.empty());
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.model.find("int8"), std::string::npos) << c.paths.model;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.model.empty());
}

TEST(AudioTaggingInitResolve, AutoInitRules) {
  AudioTaggingEngineConfig c;
  SoInitError e = ResolveAudioTaggingInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S("/no/such/at/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  e = ResolveAudioTaggingInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S("/no/such/at/dir")}, {"modelType", S("spleeter")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be zipformer or ced (or auto)");
  // The option rows run before the model I/O.
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S("/no/such/at/dir")}, {"topK", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "topK");
  // A pack whose name gives no kind is a detect failure: there is no silent "ced".
  ModelDir noKind("some-pack", {"model.onnx", "class_labels_indices.csv"});
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S(noKind.str().c_str())}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  // An explicit modelType decides the kind of such a pack.
  e = ResolveAudioTaggingInit(Opts({{"modelDir", S(noKind.str().c_str())}, {"modelType", S(" ZipFormer ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "zipformer");
}

TEST(AudioTaggingInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kInvalidOption), "AUDIO_TAGGING_INVALID_ARGUMENT");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kModel), "AUDIO_TAGGING_INIT_FAILED");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kDetect), "AUDIO_TAGGING_INIT_FAILED");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kLoad), "AUDIO_TAGGING_INIT_FAILED");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kOutOfMemory), "AUDIO_TAGGING_OUT_OF_MEMORY");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kProvider), "AUDIO_TAGGING_PROVIDER_FAILED");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kBusy), "AUDIO_TAGGING_INSTANCE_BUSY");
  EXPECT_STREQ(kAudioTaggingCodes.codeFor(SoInitErrorKind::kInstance), "AUDIO_TAGGING_INSTANCE_NOT_FOUND");
}

TEST(AudioTaggingInitResolve, LoadErrorKinds) {
  sherpaonnx::AudioTaggingInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::AudioTaggingLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::AudioTaggingLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::AudioTaggingLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::AudioTaggingLoadError(r).message, "Audio tagging engine load failed");
}
