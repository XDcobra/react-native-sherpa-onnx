// Host tests of the shared punctuation init (offline CT-Transformer and streaming CNN-BiLSTM): the
// defaults, the option rows, the init mode rules, the model kind rules per engine, the model
// detection of an auto init (the quantization included), the custom path validation (a missing
// required path is an invalid option) and the error kinds (-> the punctuation code row).
// Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "sherpa-onnx-punctuation-init-defaults.h"
#include "sherpa-onnx-punctuation-init.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::kPunctuationCodes;
using sherpaonnx::kPunctuationOfflineInitRows;
using sherpaonnx::kPunctuationOnlineInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::PunctuationOfflineEngineConfig;
using sherpaonnx::PunctuationOnlineEngineConfig;
using sherpaonnx::ResolvePunctuationOfflineInit;
using sherpaonnx::ResolvePunctuationOnlineInit;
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
    root = fs::temp_directory_path() / ("punct_init_resolve_" + std::to_string(std::rand()));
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
const OptionMap kCtPath = Opts({{"ct_transformer", S("/m/ct.onnx")}});
const OptionMap kOnlinePaths = Opts({{"cnn_bilstm", S("/m/cnn.onnx")}, {"bpe_vocab", S("/m/bpe.vocab")}});

}  // namespace

TEST(PunctuationInitResolve, DefaultsOfBothEngines) {
  PunctuationOfflineEngineConfig off;
  SoInitError e = ResolvePunctuationOfflineInit(Custom("ct_transformer"), kCtPath, &off);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(off.ctTransformerPath, "/m/ct.onnx");
  EXPECT_EQ(off.modelType, "ct_transformer");
  EXPECT_EQ(off.numThreads, 1);
  EXPECT_EQ(off.provider, "cpu");
  EXPECT_FALSE(off.debug);
  ASSERT_EQ(off.detectedModels.size(), 1u);
  EXPECT_EQ(off.detectedModels[0].type, "ct_transformer");
  EXPECT_EQ(off.detectedModels[0].modelDir, "custom");

  PunctuationOnlineEngineConfig on;
  e = ResolvePunctuationOnlineInit(Custom("cnn_bilstm"), kOnlinePaths, &on);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(on.cnnBilstmPath, "/m/cnn.onnx");
  EXPECT_EQ(on.bpeVocabPath, "/m/bpe.vocab");
  EXPECT_EQ(on.modelType, "cnn_bilstm");
  EXPECT_EQ(on.numThreads, 1);
  EXPECT_EQ(on.provider, "cpu");
  EXPECT_FALSE(on.debug);
}

TEST(PunctuationInitResolve, DefaultsComeFromTheSingleSource) {
  EXPECT_EQ(sherpaonnx::PunctuationInitDefaults::kNumThreads, 1);
  EXPECT_STREQ(sherpaonnx::PunctuationInitDefaults::kProvider, "cpu");
  EXPECT_FALSE(sherpaonnx::PunctuationInitDefaults::kDebug);
}

TEST(PunctuationInitResolve, OptionRowsOfBothEngines) {
  struct Row {
    const char* name;
    OptionMap options;
    bool valid;
    const char* key;  // an invalid option naming `key`
  };
  const std::vector<Row> rows = {
      {"set values", Custom("ct_transformer", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}), true, ""},
      {"numThreads below 1 takes the default", Custom("ct_transformer", {{"numThreads", N(0)}}), true, ""},
      {"blank provider is the default", Custom("ct_transformer", {{"provider", S("   ")}}), true, ""},
      {"not whole", Custom("ct_transformer", {{"numThreads", N(1.5)}}), false, "numThreads"},
      {"outside int32", Custom("ct_transformer", {{"numThreads", N(3e10)}}), false, "numThreads"},
      {"NaN", Custom("ct_transformer", {{"numThreads", N(kNaN)}}), false, "numThreads"},
      {"infinity", Custom("ct_transformer", {{"numThreads", N(kInf)}}), false, "numThreads"},
      {"wrong type", Custom("ct_transformer", {{"debug", S("yes")}}), false, "debug"},
      {"provider type", Custom("ct_transformer", {{"provider", N(1)}}), false, "provider"},
      {"unsupported", Custom("ct_transformer", {{"provider", OptionValue::Unsupported()}}), false, "provider"},
  };
  for (const Row& r : rows) {
    PunctuationOfflineEngineConfig off;
    const SoInitError e = ResolvePunctuationOfflineInit(r.options, kCtPath, &off);
    OptionMap onlineOptions = r.options;
    onlineOptions["modelType"] = S("cnn_bilstm");
    PunctuationOnlineEngineConfig on;
    const SoInitError e2 = ResolvePunctuationOnlineInit(onlineOptions, kOnlinePaths, &on);
    if (r.valid) {
      ASSERT_FALSE(e.failed()) << r.name << ": " << e.message;
      ASSERT_FALSE(e2.failed()) << r.name << ": " << e2.message;
      EXPECT_EQ(off.numThreads, on.numThreads) << r.name;
      EXPECT_EQ(off.provider, on.provider) << r.name;
      EXPECT_EQ(off.debug, on.debug) << r.name;
      continue;
    }
    for (const SoInitError& err : {e, e2}) {
      ASSERT_TRUE(err.failed()) << r.name;
      EXPECT_EQ(err.kind, SoInitErrorKind::kInvalidOption) << r.name;
      EXPECT_STREQ(kPunctuationCodes.codeFor(err.kind), "PUNCTUATION_INVALID_ARGUMENT") << r.name;
      EXPECT_EQ(err.key, r.key) << r.name;
      EXPECT_NE(err.message.find(std::string("'") + r.key + "'"), std::string::npos) << r.name << ": " << err.message;
    }
  }
  PunctuationOfflineEngineConfig c;
  ASSERT_FALSE(ResolvePunctuationOfflineInit(
                   Custom("ct_transformer", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)}}),
                   kCtPath, &c)
                   .failed());
  EXPECT_EQ(c.numThreads, 4);
  EXPECT_EQ(c.provider, "nnapi");
  EXPECT_TRUE(c.debug);
  ASSERT_FALSE(ResolvePunctuationOfflineInit(Custom("ct_transformer", {{"numThreads", N(-2)}}), kCtPath, &c).failed());
  EXPECT_EQ(c.numThreads, 1);
}

TEST(PunctuationInitResolve, OneMessagePerCondition) {
  PunctuationOfflineEngineConfig c;
  EXPECT_EQ(ResolvePunctuationOfflineInit(Custom("ct_transformer", {{"numThreads", N(1.5)}}), kCtPath, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
  EXPECT_EQ(ResolvePunctuationOfflineInit(Custom("ct_transformer", {{"debug", N(1)}}), kCtPath, &c).message,
            "option 'debug' must be a boolean");
}

TEST(PunctuationInitResolve, TheRowKeysArePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kPunctuationOfflineInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug"}));
  keys.clear();
  for (const auto& row : kPunctuationOnlineInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug"}));
}

TEST(PunctuationInitResolve, CustomInitRules) {
  PunctuationOfflineEngineConfig off;
  PunctuationOnlineEngineConfig on;
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    SoInitError e = ResolvePunctuationOfflineInit(Custom(type), kCtPath, &off);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
    e = ResolvePunctuationOnlineInit(Custom(type), kOnlinePaths, &on);
    EXPECT_EQ(e.key, "modelType") << type;
  }
  // The kind of the other engine and an unknown kind are invalid options naming the engine's kind.
  SoInitError e = ResolvePunctuationOfflineInit(Custom("cnn_bilstm"), kCtPath, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be ct_transformer");
  e = ResolvePunctuationOfflineInit(Custom("whisper"), kCtPath, &off);
  EXPECT_EQ(e.message, "option 'modelType' must be ct_transformer");
  e = ResolvePunctuationOnlineInit(Custom("ct_transformer"), kOnlinePaths, &on);
  EXPECT_EQ(e.message, "option 'modelType' must be cnn_bilstm");
  // Paths are required; a missing required path among others is an invalid option too.
  e = ResolvePunctuationOfflineInit(Custom("ct_transformer"), {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = ResolvePunctuationOfflineInit(Custom("ct_transformer"), Opts({{"ct_transformer", S("   ")}}), &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  e = ResolvePunctuationOfflineInit(Custom("ct_transformer"), Opts({{"cnn_bilstm", S("/c")}}), &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kPunctuationCodes.codeFor(e.kind), "PUNCTUATION_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "CT-Transformer (offline): missing required paths in modelPaths: ct_transformer");
  e = ResolvePunctuationOnlineInit(Custom("cnn_bilstm"), Opts({{"cnn_bilstm", S("/c")}}), &on);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "CNN-BiLSTM (online): missing required paths in modelPaths: bpe_vocab");
  e = ResolvePunctuationOnlineInit(Custom("cnn_bilstm"), Opts({{"bpe_vocab", S("/b")}}), &on);
  EXPECT_EQ(e.message, "CNN-BiLSTM (online): missing required paths in modelPaths: cnn_bilstm");
  // The type is read with the kind table rule (case, spacing); the paths are trimmed.
  e = ResolvePunctuationOnlineInit(Custom(" CNN_BILSTM "),
                                   Opts({{"cnn_bilstm", S(" /m/c.onnx ")}, {"bpe_vocab", S(" /m/b.vocab ")}}), &on);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(on.cnnBilstmPath, "/m/c.onnx");
  EXPECT_EQ(on.bpeVocabPath, "/m/b.vocab");
}

TEST(PunctuationInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("punct-ct-transformer", {"tokens.json", "model.onnx", "model.fp16.onnx"});
  PunctuationOfflineEngineConfig c;
  SoInitError e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S(dir.str().c_str())}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.modelType, "ct_transformer");
  EXPECT_NE(c.ctTransformerPath.find("model.onnx"), std::string::npos) << c.ctTransformerPath;
  EXPECT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S(" fp16 ")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.ctTransformerPath.find("fp16"), std::string::npos) << c.ctTransformerPath;
  // A quantization the pack does not have falls back per file (a complete set, not a failure).
  e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S(dir.str().c_str())}, {"quantization", S("int8")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.ctTransformerPath.empty());
}

TEST(PunctuationInitResolve, AutoInitRules) {
  PunctuationOfflineEngineConfig off;
  PunctuationOnlineEngineConfig on;
  SoInitError e = ResolvePunctuationOfflineInit({}, {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = ResolvePunctuationOnlineInit(Opts({{"modelDir", S("   ")}}), {}, &on);
  EXPECT_EQ(e.key, "modelDir");
  e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S("/no/such/punct/dir")}}), {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_NE(e.message.find("does not exist"), std::string::npos) << e.message;
  e = ResolvePunctuationOfflineInit(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  // An unknown or foreign model type is an invalid option before any directory is read.
  e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S("/no/such/punct/dir")}, {"modelType", S("whisper")}}), {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be ct_transformer (or auto)");
  e = ResolvePunctuationOnlineInit(Opts({{"modelDir", S("/no/such/punct/dir")}, {"modelType", S("ct_transformer")}}), {}, &on);
  EXPECT_EQ(e.message, "option 'modelType' must be cnn_bilstm (or auto)");
  // The option rows run before the model I/O.
  e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S("/no/such/punct/dir")}, {"numThreads", S("two")}}), {}, &off);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(PunctuationInitResolve, DirectionMismatchMessagesMatchJavaScript) {
  // Mirrored in src/detect/__tests__/modelDirectionMismatch.test.ts.
  PunctuationOfflineEngineConfig off;
  PunctuationOnlineEngineConfig on;
  ModelDir online("punct-online", {"bpe.vocab", "model.onnx"});
  auto e = ResolvePunctuationOfflineInit(Opts({{"modelDir", S(online.str().c_str())}}), {}, &off);
  EXPECT_STREQ(kPunctuationCodes.codeFor(e.kind), "PUNCTUATION_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "model is streaming-only; createPunctuation needs an offline model");

  ModelDir offline("punct-offline", {"tokens.json", "model.onnx"});
  e = ResolvePunctuationOnlineInit(Opts({{"modelDir", S(offline.str().c_str())}}), {}, &on);
  EXPECT_STREQ(kPunctuationCodes.codeFor(e.kind), "PUNCTUATION_INVALID_ARGUMENT");
  EXPECT_EQ(e.message, "model is incompatible with streaming; createStreamingPunctuation needs a streaming model");
}

TEST(PunctuationInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kInvalidOption), "PUNCTUATION_INVALID_ARGUMENT");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kModel), "PUNCTUATION_INIT_FAILED");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kDetect), "PUNCTUATION_INIT_FAILED");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kLoad), "PUNCTUATION_INIT_FAILED");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kOutOfMemory), "PUNCTUATION_OUT_OF_MEMORY");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kProvider), "PUNCTUATION_PROVIDER_FAILED");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kBusy), "PUNCTUATION_INSTANCE_BUSY");
  EXPECT_STREQ(kPunctuationCodes.codeFor(SoInitErrorKind::kInstance), "PUNCTUATION_INSTANCE_NOT_FOUND");
}

TEST(PunctuationInitResolve, LoadErrorKinds) {
  sherpaonnx::PunctuationInitializeResult r;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::PunctuationLoadError(r).kind, SoInitErrorKind::kLoad);
  r.outOfMemory = true;
  EXPECT_EQ(sherpaonnx::PunctuationLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.outOfMemory = false;
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::PunctuationLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.error.clear();
  EXPECT_EQ(sherpaonnx::PunctuationLoadError(r).message, "Punctuation engine load failed");
}
