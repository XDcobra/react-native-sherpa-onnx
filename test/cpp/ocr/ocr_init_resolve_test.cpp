// Host tests of the shared OCR init (one Resolve for both platforms): the defaults, the option
// rows, the init mode rules, the model family rules, the model detection of an auto init (the
// quantization included), the custom path validation (a missing required path is an invalid
// option), the error kinds (-> the OCR code row), and the Load safety net / engine invariants.
// Compiled with the model detect sources; no model is loaded.
#include "OcrEngineConfig.h"
#include "OcrRunTracker.h"
#include "OptionMap.h"
#include "sherpa-onnx-ocr-init-defaults.h"
#include "sherpa-onnx-ocr-init.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using sherpa_onnx::ocr::OcrEngineConfig;
using sherpaonnx::kOcrCodes;
using sherpaonnx::kOcrInitRows;
using sherpaonnx::OcrInitDefaults;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveOcrInit;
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
    root = fs::temp_directory_path() / ("ocr_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kPpocrPaths =
    Opts({{"det", S("/m/det.onnx")}, {"rec", S("/m/rec.onnx")}, {"rec_dict", S("/m/rec.yml")}});

}  // namespace

TEST(OcrInitResolve, Defaults) {
  OcrEngineConfig c;
  SoInitError e = ResolveOcrInit(Custom("ppocr"), kPpocrPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ppocr");
  EXPECT_EQ(c.paths.det, "/m/det.onnx");
  EXPECT_EQ(c.paths.rec, "/m/rec.onnx");
  EXPECT_EQ(c.paths.rec_dict, "/m/rec.yml");
  EXPECT_EQ(c.num_threads, 4);
  EXPECT_EQ(c.max_side_len, 960);
  EXPECT_TRUE(c.use_orientation_cls);
  EXPECT_FLOAT_EQ(c.det_box_thresh, -1.f);
  EXPECT_FLOAT_EQ(c.det_box_score_thresh, -1.f);
  EXPECT_FLOAT_EQ(c.det_unclip_ratio, 1.5f);
  EXPECT_EQ(c.max_new_tokens, 0);
  EXPECT_EQ(c.max_pixels, 0);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_EQ(c.quantization, "");
  // A custom init without a modelDir works from the folder of its paths.
  EXPECT_EQ(c.modelDir, "/m");
  ASSERT_EQ(c.detectedModels.size(), 1u);
  EXPECT_EQ(c.detectedModels[0].type, "ppocr");
  EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
}

TEST(OcrInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(OcrInitDefaults::kNumThreads, 4);
  EXPECT_EQ(OcrInitDefaults::kMaxSideLen, 960);
  EXPECT_TRUE(OcrInitDefaults::kEnableOrientationClassifier);
  EXPECT_FLOAT_EQ(OcrInitDefaults::kDetUnclipRatio, 1.5f);
  EXPECT_STREQ(OcrInitDefaults::kProvider, "cpu");
  // The load options a caller builds itself start from the same values.
  sherpa_onnx::ocr::OcrLoadOptions options;
  EXPECT_EQ(options.num_threads, OcrInitDefaults::kNumThreads);
  EXPECT_EQ(options.max_side_len, OcrInitDefaults::kMaxSideLen);
  EXPECT_EQ(options.provider, "cpu");
}

TEST(OcrInitResolve, OptionRows) {
  OcrEngineConfig c;
  SoInitError e = ResolveOcrInit(
      Custom("doctr", {{"numThreads", N(2)},
                       {"provider", S(" xnnpack ")},
                       {"maxSideLen", N(640)},
                       {"enableOrientationClassifier", B(false)},
                       {"detBoxThresh", N(0.2)},
                       {"detBoxScoreThresh", N(0.25)},
                       {"detUnclipRatio", N(2)},
                       {"maxNewTokens", N(512)},
                       {"maxPixels", N(100000)},
                       {"quantization", S(" int8 ")}}),
      Opts({{"det", S("/m/d.onnx")}, {"rec", S("/m/r.onnx")}, {"manifest", S("/m/ocr_manifest.json")}}), &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "doctr");
  EXPECT_EQ(c.num_threads, 2);
  EXPECT_EQ(c.provider, "xnnpack");
  EXPECT_EQ(c.max_side_len, 640);
  EXPECT_FALSE(c.use_orientation_cls);
  EXPECT_FLOAT_EQ(c.det_box_thresh, 0.2f);
  EXPECT_FLOAT_EQ(c.det_box_score_thresh, 0.25f);
  EXPECT_FLOAT_EQ(c.det_unclip_ratio, 2.f);
  EXPECT_EQ(c.max_new_tokens, 512);
  EXPECT_EQ(c.max_pixels, 100000);
  EXPECT_EQ(c.quantization, "int8");
}

TEST(OcrInitResolve, CountsBelowOneTakeTheDefault) {
  OcrEngineConfig c;
  for (double below : {0.0, -3.0}) {
    ASSERT_FALSE(ResolveOcrInit(Custom("ppocr", {{"numThreads", N(below)}, {"maxSideLen", N(below)}}), kPpocrPaths, &c)
                     .failed());
    EXPECT_EQ(c.num_threads, 4) << below;
    EXPECT_EQ(c.max_side_len, 960) << below;
  }
  ASSERT_FALSE(ResolveOcrInit(Custom("ppocr", {{"provider", S("   ")}}), kPpocrPaths, &c).failed());
  EXPECT_EQ(c.provider, "cpu");
  // A negative detector threshold is passed through (the family default applies in the backend).
  ASSERT_FALSE(ResolveOcrInit(Custom("ppocr", {{"detBoxThresh", N(-5)}}), kPpocrPaths, &c).failed());
  EXPECT_FLOAT_EQ(c.det_box_thresh, -5.f);
}

TEST(OcrInitResolve, InvalidOptionRows) {
  OcrEngineConfig c;
  struct Bad {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const std::vector<Bad> bad = {
      {"threads not whole", Custom("ppocr", {{"numThreads", N(1.5)}}), "numThreads"},
      {"side not whole", Custom("ppocr", {{"maxSideLen", N(960.5)}}), "maxSideLen"},
      {"outside int32", Custom("ppocr", {{"numThreads", N(3e10)}}), "numThreads"},
      {"NaN", Custom("ppocr", {{"numThreads", N(kNaN)}}), "numThreads"},
      {"infinity", Custom("ppocr", {{"detUnclipRatio", N(kInf)}}), "detUnclipRatio"},
      {"tokens negative", Custom("ppocr", {{"maxNewTokens", N(-1)}}), "maxNewTokens"},
      {"tokens not whole", Custom("ppocr", {{"maxNewTokens", N(0.5)}}), "maxNewTokens"},
      {"pixels negative", Custom("ppocr", {{"maxPixels", N(-4)}}), "maxPixels"},
      {"wrong type", Custom("ppocr", {{"enableOrientationClassifier", S("yes")}}), "enableOrientationClassifier"},
      {"provider type", Custom("ppocr", {{"provider", N(1)}}), "provider"},
      {"unsupported", Custom("ppocr", {{"provider", OptionValue::Unsupported()}}), "provider"},
  };
  for (const Bad& b : bad) {
    SoInitError e = ResolveOcrInit(b.options, kPpocrPaths, &c);
    ASSERT_TRUE(e.failed()) << b.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << b.name;
    EXPECT_STREQ(kOcrCodes.codeFor(e.kind), "OCR_INVALID_ARGUMENT") << b.name;
    EXPECT_EQ(e.key, b.key) << b.name;
    EXPECT_NE(e.message.find(std::string("'") + b.key + "'"), std::string::npos) << b.name << ": " << e.message;
  }
}

TEST(OcrInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kOcrInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "maxSideLen", "enableOrientationClassifier",
                                            "detBoxThresh", "detBoxScoreThresh", "detUnclipRatio", "maxNewTokens",
                                            "maxPixels"}));
}

TEST(OcrInitResolve, CustomInitRules) {
  OcrEngineConfig c;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = ResolveOcrInit(Custom(type), kPpocrPaths, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  SoInitError e = ResolveOcrInit(Custom("tesseract"), kPpocrPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_NE(e.message.find("option 'modelType' must be "), std::string::npos) << e.message;
  e = ResolveOcrInit(Custom("ppocr"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  // A missing required path is an invalid option, with the shared message.
  e = ResolveOcrInit(Custom("ppocr"), Opts({{"det", S("/m/det.onnx")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kOcrCodes.codeFor(e.kind), "OCR_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("missing required paths in modelPaths: rec, rec_dict"), std::string::npos) << e.message;
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = ResolveOcrInit(Custom(" PPOCR "), kPpocrPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ppocr");
  // An explicit modelDir wins over the folder of the paths.
  e = ResolveOcrInit(Custom("ppocr", {{"modelDir", S(" /pack ")}}), kPpocrPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelDir, "/pack");
}

TEST(OcrInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("ppocrv6-tiny", {"det.onnx", "det.int8.onnx", "rec.onnx", "rec.int8.onnx", "rec_inference.yml"});
  OcrEngineConfig c;
  SoInitError e = ResolveOcrInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ppocr");
  EXPECT_FALSE(c.paths.det.empty());
  EXPECT_EQ(c.modelDir, dir.str());
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolveOcrInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" int8 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.det.find("int8"), std::string::npos) << c.paths.det;
  EXPECT_NE(c.paths.rec.find("int8"), std::string::npos) << c.paths.rec;
  EXPECT_EQ(c.quantization, "int8");
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolveOcrInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("fp16")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.paths.det.empty());
  EXPECT_FALSE(c.paths.rec.empty());
}

TEST(OcrInitResolve, AutoInitRules) {
  OcrEngineConfig c;
  SoInitError e = ResolveOcrInit({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolveOcrInit(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolveOcrInit(Opts({{"modelDir", S("/no/such/ocr/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  e = ResolveOcrInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  e = ResolveOcrInit(Opts({{"modelDir", S("/no/such/ocr/dir")}, {"modelType", S("tesseract")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_NE(e.message.find(" (or auto)"), std::string::npos) << e.message;
  // The option rows run before the model I/O.
  e = ResolveOcrInit(Opts({{"modelDir", S("/no/such/ocr/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
  // A directory that holds no pack is a detect failure, not a silent load.
  ModelDir none("ocr-empty", {"readme.txt"});
  e = ResolveOcrInit(Opts({{"modelDir", S(none.str().c_str())}, {"modelType", S(" PPOCR ")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
}

TEST(OcrInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kInvalidOption), "OCR_INVALID_ARGUMENT");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kModel), "OCR_INIT_FAILED");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kDetect), "OCR_INIT_FAILED");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kLoad), "OCR_INIT_FAILED");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kOutOfMemory), "OCR_OUT_OF_MEMORY");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kProvider), "OCR_PROVIDER_FAILED");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kBusy), "OCR_INSTANCE_BUSY");
  EXPECT_STREQ(kOcrCodes.codeFor(SoInitErrorKind::kInstance), "OCR_INSTANCE_NOT_FOUND");
}

TEST(OcrInitResolve, LoadErrorKinds) {
  sherpa_onnx::ocr::OcrInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::OcrLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::OcrLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::OcrLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::OcrLoadError(r).message, "OCR engine load failed");
}

// The engine side: the last-line safety net of Load and the invariants of a resolved config.
TEST(OcrEngineConfig, LoadSafetyNetTakesTheDefaultsBelowOne) {
  sherpa_onnx::ocr::OcrLoadOptions o;
  o.num_threads = 0;
  o.max_side_len = -5;
  sherpa_onnx::ocr::SanitizeOcrLoadOptions(o);
  EXPECT_EQ(o.num_threads, 4);
  EXPECT_EQ(o.max_side_len, 960);
  o.num_threads = 2;
  o.max_side_len = 320;
  sherpa_onnx::ocr::SanitizeOcrLoadOptions(o);
  EXPECT_EQ(o.num_threads, 2);
  EXPECT_EQ(o.max_side_len, 320);
}

TEST(OcrEngineConfig, Invariants) {
  std::string error;
  OcrEngineConfig c;
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "ppocr";
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("model folder or model paths"), std::string::npos) << error;
  c.modelDir = "/m";
  EXPECT_TRUE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error)) << error;
  c.num_threads = 0;
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("num_threads >= 1"), std::string::npos) << error;
  c.num_threads = 4;
  c.max_side_len = 0;
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  c.max_side_len = 960;
  c.max_pixels = -1;
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  c.max_pixels = 0;
  c.provider.clear();
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
  c.provider = "cpu";
  c.modelType = "auto";
  EXPECT_FALSE(sherpa_onnx::ocr::OcrEngineConfigInvariants(c, &error));
}

TEST(OcrRunTracker, StopAllStopsTheRegisteredRunsOfOneInstance) {
  sherpa_onnx::ocr::OcrRunTracker tracker;
  auto a = tracker.Begin("a");
  auto b = tracker.Begin("a");
  auto other = tracker.Begin("b");
  EXPECT_EQ(tracker.Count("a"), 2u);
  tracker.StopAll("a");
  EXPECT_TRUE(a->IsStopped());
  EXPECT_TRUE(b->IsStopped());
  EXPECT_FALSE(other->IsStopped());
  tracker.End("a", a);
  tracker.End("a", b);
  EXPECT_EQ(tracker.Count("a"), 0u);
  // A run that begins after the stop is not stopped (its lease fails when the engine is closing).
  EXPECT_FALSE(tracker.Begin("a")->IsStopped());
}
