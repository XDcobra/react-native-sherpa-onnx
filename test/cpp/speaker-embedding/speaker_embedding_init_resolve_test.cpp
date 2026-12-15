// Host tests of the shared speaker embedding init: the
// defaults, the option rows, the init mode rules, the model kind rules, the model detection of an
// auto init (the quantization included), the custom path validation (a missing required path is an
// invalid option) and the error kinds (-> the speaker embedding code row). Compiled with the model
// detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-speaker-embedding-init-defaults.h"
#include "sherpa-onnx-speaker-embedding-init.h"
#include "speaker-embedding-registry.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::SpeakerEmbeddingEngineConfig;
using sherpaonnx::kSpeakerEmbeddingCodes;
using sherpaonnx::kSpeakerEmbeddingInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveSpeakerEmbeddingInit;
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
    root = fs::temp_directory_path() / ("spk_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kModelPath = Opts({{"model", S("/m/spk.onnx")}});

}  // namespace

TEST(SpeakerEmbeddingInitResolve, DefaultsOfEveryKind) {
  SpeakerEmbeddingEngineConfig c;
  for (const char* type : {"wespeaker", "3d-speaker", "nemo"}) {
    const SoInitError e = ResolveSpeakerEmbeddingInit(Custom(type), kModelPath, &c);
    ASSERT_FALSE(e.failed()) << e.message;
    EXPECT_EQ(c.modelType, type);
    EXPECT_EQ(c.paths.model, "/m/spk.onnx");
    EXPECT_EQ(c.numThreads, 1);
    EXPECT_EQ(c.provider, "cpu");
    EXPECT_FALSE(c.debug);
    ASSERT_EQ(c.detectedModels.size(), 1u);
    EXPECT_EQ(c.detectedModels[0].type, type);
    EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
  }
}

TEST(SpeakerEmbeddingInitResolve, TheAliasesOfTheKindTableAreAccepted) {
  SpeakerEmbeddingEngineConfig c;
  for (const char* alias : {"3dspeaker", "3d_speaker", " 3D-Speaker "}) {
    const SoInitError e = ResolveSpeakerEmbeddingInit(Custom(alias), kModelPath, &c);
    ASSERT_FALSE(e.failed()) << alias << ": " << e.message;
    EXPECT_EQ(c.modelType, "3d-speaker") << alias;
  }
}

TEST(SpeakerEmbeddingInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::SpeakerEmbeddingInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::SpeakerEmbeddingInitDefaults::kDebug);
}

TEST(SpeakerEmbeddingInitResolve, OptionRows) {
  SpeakerEmbeddingEngineConfig c;
  SoInitError e = ResolveSpeakerEmbeddingInit(
      Custom("nemo", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}), kModelPath, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  for (double below : {0.0, -2.0}) {
    ASSERT_FALSE(ResolveSpeakerEmbeddingInit(Custom("nemo", {{"numThreads", N(below)}}), kModelPath, &c).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  ASSERT_FALSE(ResolveSpeakerEmbeddingInit(Custom("nemo", {{"provider", S("   ")}}), kModelPath, &c).failed());
  EXPECT_EQ(c.provider, "cpu");

  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"not whole", Custom("nemo", {{"numThreads", N(1.5)}}), "numThreads"},
      {"outside int32", Custom("nemo", {{"numThreads", N(3e10)}}), "numThreads"},
      {"NaN", Custom("nemo", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("nemo", {{"numThreads", N(kInf)}}), "numThreads"},
      {"wrong type", Custom("nemo", {{"debug", S("yes")}}), "debug"},
      {"provider type", Custom("nemo", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("nemo", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    e = ResolveSpeakerEmbeddingInit(b.options, kModelPath, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kSpeakerEmbeddingCodes.codeFor(e.kind), "SPEAKER_EMBEDDING_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveSpeakerEmbeddingInit(Custom("nemo", {{"numThreads", N(1.5)}}), kModelPath, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
}

TEST(SpeakerEmbeddingInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kSpeakerEmbeddingInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug"}));
}

TEST(SpeakerEmbeddingInitResolve, CustomInitRules) {
  SpeakerEmbeddingEngineConfig c;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveSpeakerEmbeddingInit(Custom(type), kModelPath, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveSpeakerEmbeddingInit(Custom("whisper"), kModelPath, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be wespeaker, 3d-speaker or nemo");
  e = ResolveSpeakerEmbeddingInit(Custom("nemo"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveSpeakerEmbeddingInit(Custom("nemo"), Opts({{"model", S("  ")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  // A missing required path among others is an invalid option too, with the shared message.
  e = ResolveSpeakerEmbeddingInit(Custom("wespeaker"), Opts({{"tokens", S("/t")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSpeakerEmbeddingCodes.codeFor(e.kind), "SPEAKER_EMBEDDING_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "wespeaker: missing required paths in modelPaths: model");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveSpeakerEmbeddingInit(Custom(" NeMo "), Opts({{"model", S(" /m/n.onnx ")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "nemo");
  EXPECT_EQ(c.paths.model, "/m/n.onnx");
}

TEST(SpeakerEmbeddingInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("wespeaker-pack", {"wespeaker_en_voxceleb_resnet34.onnx", "wespeaker_en_voxceleb_resnet34.int8.onnx"});
  SpeakerEmbeddingEngineConfig c;
  SoInitError e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "wespeaker");
  EXPECT_FALSE(c.paths.model.empty());
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.model.find("int8"), std::string::npos) << c.paths.model;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.model.empty());
}

TEST(SpeakerEmbeddingInitResolve, AutoInitRules) {
  SpeakerEmbeddingEngineConfig c;
  SoInitError e = ResolveSpeakerEmbeddingInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S("/no/such/spk/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  e = ResolveSpeakerEmbeddingInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S("/no/such/spk/dir")}, {"modelType", S("whisper")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be wespeaker, 3d-speaker or nemo (or auto)");
  // The option rows run before the model I/O.
  e = ResolveSpeakerEmbeddingInit(Opts({{"modelDir", S("/no/such/spk/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(SpeakerEmbeddingInitResolve, ManagerInitNeedsAWholeDimOfAtLeastOne) {
  sherpaonnx::SpeakerEmbeddingManagerConfig m;
  SoInitError e = sherpaonnx::ResolveSpeakerEmbeddingManagerInit(Opts({{"dim", N(192)}}), {}, &m);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(m.dim, 192);
  struct Bad {
    OptionMap options;
    const char* message;
  };
  const std::vector<Bad> bad = {
      {{}, "option 'dim' is required"},
      {Opts({{"dim", N(0)}}), "option 'dim' must be at least 1"},
      {Opts({{"dim", N(-3)}}), "option 'dim' must be at least 1"},
      {Opts({{"dim", N(1.5)}}), "option 'dim' must be a whole number in the 32-bit range"},
      {Opts({{"dim", N(kNaN)}}), "option 'dim' must be a finite number"},
      {Opts({{"dim", S("192")}}), "option 'dim' must be a number"},
  };
  for (const Bad& b : bad) {
    e = sherpaonnx::ResolveSpeakerEmbeddingManagerInit(b.options, {}, &m);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.message;
    EXPECT_EQ(e.key, "dim") << b.message;
    EXPECT_STREQ(sherpaonnx::kSpeakerEmbeddingManagerCodes.codeFor(e.kind), "SPEAKER_EMBEDDING_INVALID_ARGUMENT");
    EXPECT_EQ(e.message, b.message);
  }
}

TEST(SpeakerEmbeddingInitResolve, CodeRowOfEveryKind) {
  struct Row {
    SoInitErrorKind kind;
    const char* extractor;
    const char* manager;
  };
  const Row rows[] = {
      {SoInitErrorKind::kInvalidOption, "SPEAKER_EMBEDDING_INVALID_ARGUMENT", "SPEAKER_EMBEDDING_INVALID_ARGUMENT"},
      {SoInitErrorKind::kModel, "SPEAKER_EMBEDDING_INIT_FAILED", "SPEAKER_EMBEDDING_MANAGER_FAILED"},
      {SoInitErrorKind::kDetect, "SPEAKER_EMBEDDING_INIT_FAILED", "SPEAKER_EMBEDDING_MANAGER_FAILED"},
      {SoInitErrorKind::kLoad, "SPEAKER_EMBEDDING_INIT_FAILED", "SPEAKER_EMBEDDING_MANAGER_FAILED"},
      {SoInitErrorKind::kOutOfMemory, "SPEAKER_EMBEDDING_OUT_OF_MEMORY", "SPEAKER_EMBEDDING_OUT_OF_MEMORY"},
      {SoInitErrorKind::kProvider, "SPEAKER_EMBEDDING_PROVIDER_FAILED", "SPEAKER_EMBEDDING_MANAGER_FAILED"},
      {SoInitErrorKind::kBusy, "SPEAKER_EMBEDDING_INSTANCE_BUSY", "SPEAKER_EMBEDDING_INSTANCE_BUSY"},
      {SoInitErrorKind::kInstance, "SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND", "SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND"},
  };
  for (const Row& r : rows) {
    EXPECT_STREQ(kSpeakerEmbeddingCodes.codeFor(r.kind), r.extractor);
    EXPECT_STREQ(sherpaonnx::kSpeakerEmbeddingManagerCodes.codeFor(r.kind), r.manager);
  }
}

TEST(SpeakerEmbeddingInitResolve, LoadErrorKinds) {
  sherpaonnx::SpeakerEmbeddingInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingLoadError(r).message, "Speaker embedding engine load failed");
  sherpaonnx::SpeakerEmbeddingManagerLoadResult m;
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingManagerLoadError(m).message, "Speaker embedding manager create failed");
  m.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::SpeakerEmbeddingManagerLoadError(m).kind, SoInitErrorKind::kOutOfMemory);
}

TEST(SpeakerEmbeddingInitResolve, TheSharedRegistriesAreOneObjectPerProcess) {
  // Both platforms and every translation unit reach the same registry (speaker-embedding-registry.h).
  EXPECT_EQ(&sherpaonnx::SpeakerEmbeddingExtractors(), &sherpaonnx::SpeakerEmbeddingExtractors());
  EXPECT_EQ(&sherpaonnx::SpeakerEmbeddingManagers(), &sherpaonnx::SpeakerEmbeddingManagers());
}
