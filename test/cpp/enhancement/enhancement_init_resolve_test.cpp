// Host tests of the shared enhancement init (offline and streaming engine, one Resolve): the
// defaults, the option rows, the init mode rules, the model kind rules, the model detection of an
// auto init (the quantization included), the custom path validation (a missing required path is an
// invalid option) and the error kinds (-> the enhancement code row). Compiled with the model
// detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-enhancement-init-defaults.h"
#include "sherpa-onnx-enhancement-init.h"
#include "sherpa-onnx-ort-guard-utils.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::EnhancementEngineConfig;
using sherpaonnx::kEnhancementCodes;
using sherpaonnx::kEnhancementInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveEnhancementInit;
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
    root = fs::temp_directory_path() / ("enh_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kVoxLockPaths = Opts({{"enrollModel", S("/m/enroll.onnx")}, {"chunkModel", S("/m/chunk.onnx")}});

}  // namespace

TEST(EnhancementInitResolve, DefaultsOfEveryKind) {
  EnhancementEngineConfig c;
  for (const char* type : {"gtcrn", "dpdfnet"}) {
    const SoInitError e = ResolveEnhancementInit(Custom(type), kModelPath, &c, /*streaming=*/false);
    ASSERT_FALSE(e.failed()) << e.message;
    EXPECT_EQ(c.modelType, type);
    EXPECT_EQ(c.paths.model, "/m/x.onnx");
    EXPECT_EQ(c.numThreads, 1);
    EXPECT_EQ(c.provider, "cpu");
    EXPECT_FALSE(c.debug);
    ASSERT_EQ(c.detectedModels.size(), 1u);
    EXPECT_EQ(c.detectedModels[0].type, type);
    EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
  }
  const SoInitError e = ResolveEnhancementInit(Custom("voxlock"), kVoxLockPaths, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "voxlock");
  EXPECT_EQ(c.paths.enrollModel, "/m/enroll.onnx");
  EXPECT_EQ(c.paths.chunkModel, "/m/chunk.onnx");
}

TEST(EnhancementInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::EnhancementInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::EnhancementInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::EnhancementInitDefaults::kDebug);
}

TEST(EnhancementInitResolve, OptionRows) {
  EnhancementEngineConfig c;
  SoInitError e = ResolveEnhancementInit(
      Custom("gtcrn", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}), kModelPath, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  for (double below : {0.0, -2.0}) {
    ASSERT_FALSE(ResolveEnhancementInit(Custom("gtcrn", {{"numThreads", N(below)}}), kModelPath, &c, /*streaming=*/false).failed());
    EXPECT_EQ(c.numThreads, 1);
  }
  ASSERT_FALSE(ResolveEnhancementInit(Custom("gtcrn", {{"provider", S("   ")}}), kModelPath, &c, /*streaming=*/false).failed());
  EXPECT_EQ(c.provider, "cpu");

  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"not whole", Custom("gtcrn", {{"numThreads", N(1.5)}}), "numThreads"},
      {"outside int32", Custom("gtcrn", {{"numThreads", N(3e10)}}), "numThreads"},
      {"NaN", Custom("gtcrn", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("gtcrn", {{"numThreads", N(kInf)}}), "numThreads"},
      {"wrong type", Custom("gtcrn", {{"debug", S("yes")}}), "debug"},
      {"provider type", Custom("gtcrn", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("gtcrn", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    e = ResolveEnhancementInit(b.options, kModelPath, &c, /*streaming=*/false);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kEnhancementCodes.codeFor(e.kind), "ENHANCEMENT_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
  EXPECT_EQ(ResolveEnhancementInit(Custom("gtcrn", {{"numThreads", N(1.5)}}), kModelPath, &c, /*streaming=*/false).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
}

TEST(EnhancementInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kEnhancementInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug"}));
}

TEST(EnhancementInitResolve, CustomInitRules) {
  EnhancementEngineConfig c;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveEnhancementInit(Custom(type), kModelPath, &c, /*streaming=*/false);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveEnhancementInit(Custom("whisper"), kModelPath, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be gtcrn, dpdfnet or voxlock");
  e = ResolveEnhancementInit(Custom("gtcrn"), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolveEnhancementInit(Custom("gtcrn"), Opts({{"model", S("  ")}}), &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  // A missing required path among others is an invalid option too, with the shared message.
  e = ResolveEnhancementInit(Custom("voxlock"), Opts({{"enrollModel", S("/e")}}), &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kEnhancementCodes.codeFor(e.kind), "ENHANCEMENT_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "VoxLock: missing required paths in modelPaths: chunkModel");
  e = ResolveEnhancementInit(Custom("dpdfnet"), Opts({{"enrollModel", S("/e")}}), &c, /*streaming=*/false);
  EXPECT_EQ(e.message, "DPDFNet: missing required paths in modelPaths: model");
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveEnhancementInit(Custom(" DpdfNet "), Opts({{"model", S(" /m/d.onnx ")}}), &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "dpdfnet");
  EXPECT_EQ(c.paths.model, "/m/d.onnx");
}

TEST(EnhancementInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("voxlock-pack", {"voxlock_enroll.onnx", "voxlock_chunk.onnx", "voxlock_enroll.fp16.onnx",
                                "voxlock_chunk.fp16.onnx"});
  EnhancementEngineConfig c;
  SoInitError e = ResolveEnhancementInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "voxlock");
  EXPECT_EQ(c.paths.chunkModel.find("fp16"), std::string::npos) << c.paths.chunkModel;
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveEnhancementInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" fp16 ")}}), {}, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.enrollModel.find("fp16"), std::string::npos) << c.paths.enrollModel;
  EXPECT_NE(c.paths.chunkModel.find("fp16"), std::string::npos) << c.paths.chunkModel;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveEnhancementInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("int8")}}), {}, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.chunkModel.empty());
}

TEST(EnhancementInitResolve, StreamingInitRejectsAModelThatFailsTheOnlineGuard) {
  if (!SHERPA_ONNX_ORT_GUARD_UTILS_HAS_ORT) GTEST_SKIP() << "Requires ONNX Runtime headers";
  ModelDir dir("gtcrn", {"gtcrn.onnx"});
  EnhancementEngineConfig c;
  const auto options = Opts({{"modelDir", S(dir.str().c_str())}});
  const auto unreadable = ResolveEnhancementInit(options, {}, &c, /*streaming=*/true);
  EXPECT_STREQ(kEnhancementCodes.codeFor(unreadable.kind), "ENHANCEMENT_INIT_FAILED");

  const auto fixture = fs::path(__FILE__).parent_path() / "../../fixtures/alignment/relu_smoke.onnx";
  fs::copy_file(fixture, dir.root / "gtcrn.onnx", fs::copy_options::overwrite_existing);
  const auto streaming = ResolveEnhancementInit(options, {}, &c, /*streaming=*/true);
  EXPECT_STREQ(kEnhancementCodes.codeFor(streaming.kind), "ENHANCEMENT_INVALID_ARGUMENT");
  EXPECT_EQ(streaming.message.find(
                "model is incompatible with streaming; createStreamingEnhancement needs a streaming model"),
            0u) << streaming.message;
  const auto offline = ResolveEnhancementInit(options, {}, &c, /*streaming=*/false);
  EXPECT_STREQ(kEnhancementCodes.codeFor(offline.kind), "ENHANCEMENT_INIT_FAILED");
}

TEST(EnhancementInitResolve, AutoInitRules) {
  EnhancementEngineConfig c;
  SoInitError e = ResolveEnhancementInit({}, {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveEnhancementInit(Opts({{"modelDir", S("   ")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveEnhancementInit(Opts({{"modelDir", S("/no/such/enh/dir")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  e = ResolveEnhancementInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveEnhancementInit(Opts({{"modelDir", S("/no/such/enh/dir")}, {"modelType", S("whisper")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be gtcrn, dpdfnet or voxlock (or auto)");
  // The option rows run before the model I/O.
  e = ResolveEnhancementInit(Opts({{"modelDir", S("/no/such/enh/dir")}, {"numThreads", S("two")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  // An explicit model type picks the matching layout; trimmed and case-insensitive.
  ModelDir vox("any-pack", {"voxlock_enroll.onnx", "voxlock_chunk.onnx"});
  e = ResolveEnhancementInit(Opts({{"modelDir", S(vox.str().c_str())}, {"modelType", S(" VOXLOCK ")}}), {}, &c, /*streaming=*/false);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "voxlock");
  // A pack of another kind than the requested one is a detect failure, not a silent load.
  e = ResolveEnhancementInit(Opts({{"modelDir", S(vox.str().c_str())}, {"modelType", S("dpdfnet")}}), {}, &c, /*streaming=*/false);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
}

TEST(EnhancementInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kInvalidOption), "ENHANCEMENT_INVALID_ARGUMENT");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kModel), "ENHANCEMENT_INIT_FAILED");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kDetect), "ENHANCEMENT_INIT_FAILED");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kLoad), "ENHANCEMENT_INIT_FAILED");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kOutOfMemory), "ENHANCEMENT_OUT_OF_MEMORY");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kProvider), "ENHANCEMENT_PROVIDER_FAILED");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kBusy), "ENHANCEMENT_INSTANCE_BUSY");
  EXPECT_STREQ(kEnhancementCodes.codeFor(SoInitErrorKind::kInstance), "ENHANCEMENT_INSTANCE_NOT_FOUND");
}

TEST(EnhancementInitResolve, LoadErrorKinds) {
  sherpaonnx::EnhancementInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::EnhancementLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::EnhancementLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::EnhancementLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::EnhancementLoadError(r).message, "Enhancement engine load failed");
}
