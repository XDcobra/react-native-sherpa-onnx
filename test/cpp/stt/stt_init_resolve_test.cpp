// Host tests of the shared offline STT init (ResolveSttInit): the defaults, the option rows, the
// envelope rules, the model options parse, the model detection of an auto init (quantization
// included), the custom path validation, the QNN path rules and the error kinds (-> the STT code
// row). Compiled with the model detect sources; no model is loaded.
#include "OptionMap.h"
#include "fake_onnx_model.h"
#include "sherpa-onnx-ort-guard-utils.h"
#include "sherpa-onnx-stt-init-defaults.h"
#include "sherpa-onnx-stt-init.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::kSttCodes;
using sherpaonnx::kSttInitRows;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveSttInit;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::SttEngineConfig;
using sherpaonnx::SttModelKind;
using sherpaonnx::SttModelOptionBlocks;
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

OptionMap Custom(const char* type, std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["initMode"] = S("custom");
  m["modelType"] = S(type);
  return m;
}
const OptionMap kTransducerPaths =
    Opts({{"encoder", S("/m/e.onnx")}, {"decoder", S("/m/d.onnx")}, {"joiner", S("/m/j.onnx")}, {"tokens", S("/m/t.txt")}});

SoInitError Resolve(const OptionMap& options, const OptionMap& paths, SttEngineConfig* c,
                    const SttModelOptionBlocks& blocks = {}) {
  return ResolveSttInit(options, paths, blocks, c);
}

struct ModelDir {
  fs::path root;
  explicit ModelDir(const std::string& name, const std::vector<std::string>& files) {
    root = fs::temp_directory_path() / ("stt_init_resolve_" + std::to_string(std::rand()));
    fs::create_directories(root / name);
    root /= name;
    for (const auto& f : files) std::ofstream(root / f) << "x";
  }
  ~ModelDir() { fs::remove_all(root.parent_path()); }
  std::string str() const { return root.string(); }
};

}  // namespace

namespace {
std::string WriteHotwords(const std::string& body) {
  const fs::path dir = fs::temp_directory_path() / ("stt_hotwords_" + std::to_string(std::rand()));
  fs::create_directories(dir);
  const fs::path file = dir / "hotwords.txt";
  std::ofstream(file) << body;
  return file.string();
}
const OptionMap kWhisperPaths =
    Opts({{"whisperEncoder", S("/m/e.onnx")}, {"whisperDecoder", S("/m/d.onnx")}, {"tokens", S("/m/t.txt")}});
}  // namespace

TEST(SttInitResolve, DefaultsOfACustomInit) {
  SttEngineConfig c;
  const SoInitError e = Resolve(Custom("transducer"), kTransducerPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.kind, SttModelKind::kTransducer);
  EXPECT_EQ(c.modelType, "transducer");
  EXPECT_TRUE(c.custom);
  EXPECT_EQ(c.paths.encoder, "/m/e.onnx");
  EXPECT_EQ(c.paths.tokens, "/m/t.txt");
  EXPECT_EQ(c.numThreads, 1);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  EXPECT_FLOAT_EQ(c.hotwordsScore, 1.5f);
  EXPECT_FLOAT_EQ(c.dither, 0.f);
  EXPECT_EQ(c.hotwordsFile, "");
  EXPECT_EQ(c.ruleFsts, "");
  EXPECT_EQ(c.ruleFars, "");
  EXPECT_EQ(c.modelingUnit, "");
  EXPECT_EQ(c.bpeVocab, "");
  ASSERT_EQ(c.detectedModels.size(), 1u);
  EXPECT_EQ(c.detectedModels[0].type, "transducer");
  EXPECT_EQ(c.detectedModels[0].modelDir, "custom");
  EXPECT_EQ(sherpaonnx::SttEngineConfigInvariants(c), "");
}

TEST(SttInitResolve, OptionRows) {
  const std::string hotwordsFile = WriteHotwords("hello world\n");  // a hotwords file is checked at resolve time
  const std::string paddedHotwords = " " + hotwordsFile + " ";
  struct Row {
    const char* name;
    OptionMap options;
    std::function<void(const SttEngineConfig&)> check;  // null: an invalid option naming `key`
    const char* key;
  };
  const std::vector<Row> rows = {
      {"set values",
       Custom("transducer", {{"numThreads", N(3)}, {"provider", S(" nnapi ")}, {"debug", B(true)},
                             {"hotwordsScore", N(2.5)}, {"dither", N(0.25)}, {"hotwordsFile", S(paddedHotwords.c_str())},
                             {"ruleFsts", S("/a.fst,/b.fst")}, {"ruleFars", S("/r.far")},
                             {"modelingUnit", S(" bpe ")}, {"bpeVocab", S(" /b.vocab ")}}),
       [&](const SttEngineConfig& c) {
         EXPECT_EQ(c.numThreads, 3);
         EXPECT_EQ(c.provider, "nnapi");
         EXPECT_TRUE(c.debug);
         EXPECT_FLOAT_EQ(c.hotwordsScore, 2.5f);
         EXPECT_FLOAT_EQ(c.dither, 0.25f);
         EXPECT_EQ(c.hotwordsFile, hotwordsFile);
         EXPECT_EQ(c.ruleFsts, "/a.fst,/b.fst");
         EXPECT_EQ(c.ruleFars, "/r.far");
         EXPECT_EQ(c.modelingUnit, "bpe");
         EXPECT_EQ(c.bpeVocab, "/b.vocab");
       },
       ""},
      {"numThreads below 1 takes the default", Custom("transducer", {{"numThreads", N(0)}}),
       [](const SttEngineConfig& c) { EXPECT_EQ(c.numThreads, 1); }, ""},
      {"negative numThreads takes the default", Custom("transducer", {{"numThreads", N(-4)}}),
       [](const SttEngineConfig& c) { EXPECT_EQ(c.numThreads, 1); }, ""},
      // A negative score is a value (hotwords score, as the streaming init always passed it).
      {"negative hotwordsScore passes through", Custom("transducer", {{"hotwordsScore", N(-2.5)}}),
       [](const SttEngineConfig& c) { EXPECT_FLOAT_EQ(c.hotwordsScore, -2.5f); }, ""},
      {"zero dither is kept", Custom("transducer", {{"dither", N(0)}}),
       [](const SttEngineConfig& c) { EXPECT_FLOAT_EQ(c.dither, 0.f); }, ""},
      {"blank text options take the default",
       Custom("transducer", {{"provider", S("  ")}, {"hotwordsFile", S("")}, {"modelingUnit", S(" \t")}}),
       [](const SttEngineConfig& c) {
         EXPECT_EQ(c.provider, "cpu");
         EXPECT_EQ(c.hotwordsFile, "");
         EXPECT_EQ(c.modelingUnit, "");
       },
       ""},
      {"numThreads not whole", Custom("transducer", {{"numThreads", N(1.5)}}), nullptr, "numThreads"},
      {"numThreads outside int32", Custom("transducer", {{"numThreads", N(3e10)}}), nullptr, "numThreads"},
      {"negative dither", Custom("transducer", {{"dither", N(-1)}}), nullptr, "dither"},
      {"NaN hotwordsScore", Custom("transducer", {{"hotwordsScore", N(kNaN)}}), nullptr, "hotwordsScore"},
      {"infinite hotwordsScore", Custom("transducer", {{"hotwordsScore", N(-kInf)}}), nullptr, "hotwordsScore"},
      {"hotwordsScore beyond the float range", Custom("transducer", {{"hotwordsScore", N(1e39)}}), nullptr,
       "hotwordsScore"},
      {"wrong type", Custom("transducer", {{"debug", S("yes")}}), nullptr, "debug"},
      {"string number", Custom("transducer", {{"numThreads", S("2")}}), nullptr, "numThreads"},
      {"unsupported", Custom("transducer", {{"ruleFsts", OptionValue::Unsupported()}}), nullptr, "ruleFsts"},
  };
  for (const Row& r : rows) {
    SttEngineConfig c;
    const SoInitError e = Resolve(r.options, kTransducerPaths, &c);
    if (r.check) {
      ASSERT_FALSE(e.failed()) << r.name << ": " << e.message;
      r.check(c);
      continue;
    }
    ASSERT_TRUE(e.failed()) << r.name;
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << r.name;
    EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT") << r.name;
    EXPECT_EQ(e.key, r.key) << r.name;
    EXPECT_NE(e.message.find(std::string("'") + r.key + "'"), std::string::npos) << r.name << ": " << e.message;
  }
}

TEST(SttInitResolve, OneMessagePerCondition) {
  SttEngineConfig c;
  EXPECT_EQ(Resolve(Custom("transducer", {{"numThreads", N(1.5)}}), kTransducerPaths, &c).message,
            "option 'numThreads' must be a whole number in the 32-bit range");
  EXPECT_EQ(Resolve(Custom("transducer", {{"hotwordsScore", N(kNaN)}}), kTransducerPaths, &c).message,
            "option 'hotwordsScore' must be a finite number");
  EXPECT_EQ(Resolve(Custom("transducer", {{"dither", N(-0.5)}}), kTransducerPaths, &c).message,
            "option 'dither' must not be negative");
}

TEST(SttInitResolve, TheRowKeysAreThePublicNames) {
  std::vector<std::string> keys;
  for (const auto& row : kSttInitRows) keys.emplace_back(row.key);
  EXPECT_EQ(keys, (std::vector<std::string>{"numThreads", "provider", "debug", "hotwordsScore", "dither",
                                            "hotwordsFile", "ruleFsts", "ruleFars", "modelingUnit", "bpeVocab"}));
}

TEST(SttInitResolve, SetConfigOnlyOptionsAreNotInitRows) {
  // decodingMethod, maxActivePaths and blankPenalty are not init options of the offline STT: an
  // init that carries them ignores them (they are rows of the setConfig resolve).
  SttEngineConfig c;
  const SoInitError e = Resolve(
      Custom("transducer", {{"decodingMethod", N(7)}, {"maxActivePaths", S("x")}, {"blankPenalty", N(kNaN)}}),
      kTransducerPaths, &c);
  ASSERT_FALSE(e.failed()) << e.message;
}

TEST(SttInitResolve, ModelOptionsAreParsedAfterTheRowsAndBeforeAnyModelIo) {
  SttEngineConfig c;
  SttModelOptionBlocks blocks;
  blocks.whisper["language"] = S("de");
  blocks.whisper["tailPaddings"] = N(500);
  SoInitError e = Resolve(Custom("transducer"), kTransducerPaths, &c, blocks);
  ASSERT_FALSE(e.failed()) << e.message;
  ASSERT_TRUE(c.modelOptions.whisper.has_value());
  EXPECT_EQ(c.modelOptions.whisper->language, std::optional<std::string>("de"));
  EXPECT_FALSE(c.modelOptions.senseVoice.has_value());

  // An empty block is an absent one.
  SttModelOptionBlocks empty;
  e = Resolve(Custom("transducer"), kTransducerPaths, &c, empty);
  ASSERT_FALSE(e.failed());
  EXPECT_FALSE(c.modelOptions.whisper.has_value());

  // A malformed block is an invalid option that names the block; it wins over a missing directory.
  SttModelOptionBlocks bad;
  bad.whisper["tailPaddings"] = N(1.5);
  e = Resolve(Opts({{"modelDir", S("/no/such/stt/dir")}}), {}, &c, bad);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelOptions");
  EXPECT_NE(e.message.find("modelOptions.whisper"), std::string::npos) << e.message;
  EXPECT_NE(e.message.find("tailPaddings"), std::string::npos) << e.message;
  e = Resolve(Custom("transducer", {{"numThreads", N(1.5)}}), kTransducerPaths, &c, bad);
  EXPECT_EQ(e.key, "numThreads");  // the rows run first
}

TEST(SttInitResolve, CustomInitRules) {
  SttEngineConfig c;
  // A concrete modelType is required; "auto" and blank are not.
  for (const char* type : {"auto", "AUTO", "  ", ""}) {
    const SoInitError e = Resolve(Custom(type), kTransducerPaths, &c);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << type;
    EXPECT_EQ(e.key, "modelType") << type;
    EXPECT_NE(e.message.find("concrete modelType"), std::string::npos) << e.message;
  }
  // The accepted kinds in the message come from the model kind table.
  SoInitError e = Resolve(Custom("not_a_real_model"), kTransducerPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelType");
  EXPECT_EQ(e.message, "option 'modelType' must be " + sherpaonnx::SttModelKindChoices());
  // Paths are required; a blank path is dropped, so none is left.
  e = Resolve(Custom("transducer"), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  e = Resolve(Custom("transducer"), Opts({{"encoder", S("   ")}}), &c);
  EXPECT_EQ(e.key, "modelPaths");
  // Missing paths among others: an invalid option (as the TS validation) with the shared message.
  e = Resolve(Custom("transducer"), Opts({{"encoder", S("/e")}, {"tokens", S("/t")}}), &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("missing required paths in modelPaths: "), std::string::npos) << e.message;
  EXPECT_NE(e.message.find("decoder"), std::string::npos) << e.message;
  EXPECT_NE(e.message.find("joiner"), std::string::npos) << e.message;
  // The type is read with the kind table rule (case, spacing) and written canonically.
  e = Resolve(Custom(" WHISPER "),
              Opts({{"whisperEncoder", S(" /w/e.onnx ")}, {"whisperDecoder", S("/w/d.onnx")}, {"tokens", S("/w/t")}}),
              &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.kind, SttModelKind::kWhisper);
  EXPECT_EQ(c.modelType, "whisper");
  EXPECT_EQ(c.paths.whisperEncoder, "/w/e.onnx");
}

TEST(SttInitResolve, QnnPathRules) {
  SttEngineConfig c;
  const OptionMap qnn = Opts({{"qnnEncoder", S("/q/encoder.bin")}, {"qnnDecoder", S("/q/decoder.bin")},
                              {"qnnJoiner", S("/q/joiner.bin")}, {"tokens", S("/q/tokens.txt")}});
  // The QNN keys replace the ONNX keys: a set with its role binaries and tokens resolves.
  // Context binaries that are no files fail before any engine is touched.
  SoInitError e = Resolve(Custom("transducer"), qnn, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  // A directory is not a context binary (the same message the engine load gives).
  ModelDir dir("pack", {"tokens.txt"});
  const std::string folder = dir.str();
  e = Resolve(Custom("transducer"),
              Opts({{"qnnEncoder", S(folder.c_str())}, {"qnnDecoder", S(folder.c_str())},
                    {"qnnJoiner", S(folder.c_str())}, {"tokens", S("/q/tokens.txt")}}),
              &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_NE(e.message.find("is not an existing file"), std::string::npos) << e.message;
  // The model type's own ONNX key next to the qnn keys is the mixing rule.
  OptionMap mixed = qnn;
  mixed["encoder"] = S("/m/e.onnx");
  e = Resolve(Custom("transducer"), mixed, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
}

TEST(SttInitResolve, AutoInitDetectsAndPassesTheQuantization) {
  ModelDir dir("paraformer", {"model.onnx", "model.int8.onnx", "tokens.txt"});
  SttEngineConfig c;
  SoInitError e = Resolve(Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("paraformer")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FALSE(c.custom);
  EXPECT_EQ(c.kind, SttModelKind::kParaformer);
  EXPECT_EQ(c.modelType, "paraformer");
  EXPECT_EQ(c.modelDir, dir.str());
  EXPECT_FALSE(c.paths.paraformerModel.empty());
  ASSERT_FALSE(c.detectedModels.empty());
  // The quantization of the request reaches the detection on both platforms.
  e = Resolve(Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("paraformer")}, {"quantization", S(" int8 ")}}),
              {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_NE(c.paths.paraformerModel.find("int8"), std::string::npos) << c.paths.paraformerModel;
  // A quantization the directory does not have falls back to the file that is there.
  e = Resolve(Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("paraformer")}, {"quantization", S("fp16")}}),
              {}, &c);
  EXPECT_FALSE(e.failed()) << e.message;
}

TEST(SttInitResolve, DetectedStreamingCtcRequiresTheStreamingEngine) {
  if (!SHERPA_ONNX_ORT_GUARD_UTILS_HAS_ORT) GTEST_SKIP() << "Requires ONNX Runtime headers";
  const auto fixture = fs::path(__FILE__).parent_path() / "../../fixtures/alignment/relu_smoke.onnx";
  std::ifstream input(fixture, std::ios::binary);
  ASSERT_TRUE(input.is_open()) << fixture;
  const std::string graph{std::istreambuf_iterator<char>(input), {}};
  const std::vector<std::pair<const char*, std::vector<const char*>>> cases = {
      {"tone_ctc", {"frame_length_ms", "state_dim", "sample_rate"}},
      {"nemo_ctc", {"window_size", "chunk_shift", "subsampling_factor", "vocab_size",
                    "cache_last_channel_dim1", "cache_last_channel_dim2", "cache_last_channel_dim3",
                    "cache_last_time_dim1", "cache_last_time_dim2", "cache_last_time_dim3"}},
      {"zipformer_ctc", {"encoder_dims", "query_head_dims", "value_head_dims", "num_heads",
                         "num_encoder_layers", "cnn_module_kernels", "left_context_len", "T",
                         "decode_chunk_len"}},
  };
  for (const auto& [type, keys] : cases) {
    SCOPED_TRACE(type);
    ModelDir dir(type, {"model.onnx", "tokens.txt"});
    std::string onnx = graph;
    for (const char* key : keys) {
      fake_onnx::PutLengthDelimited(&onnx, 14, fake_onnx::Entry(key, "16"));
    }
    fake_onnx::WriteFile(dir.root / "model.onnx", onnx);

    SttEngineConfig c;
    const auto opts = Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S(type)}});
    const auto e = Resolve(opts, {}, &c);
    EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT") << e.message;
    EXPECT_EQ(e.message, "model is streaming-only; createStt needs an offline model");

    if (std::string(type) != "tone_ctc") {
      fake_onnx::WriteFile(dir.root / "model.onnx", graph);
      const auto offline = Resolve(opts, {}, &c);
      EXPECT_FALSE(offline.failed()) << offline.message;
    }
  }
}

TEST(SttInitResolve, ReportsTheSelectedKindWhenMultipleKindsAreDetected) {
  ModelDir dir("mixed-pack", {"model.onnx", "encoder.onnx", "decoder.onnx", "tokens.txt"});
  SttEngineConfig c;
  const SoInitError e = Resolve(
      Opts({{"modelDir", S(dir.str().c_str())}, {"modelType", S("whisper")}}), {}, &c);
  ASSERT_FALSE(e.failed()) << e.message;
  ASSERT_GE(c.detectedModels.size(), 2u);
  EXPECT_TRUE(std::any_of(c.detectedModels.begin(), c.detectedModels.end(),
                          [](const auto& candidate) { return candidate.type == "paraformer"; }));
  EXPECT_EQ(c.kind, SttModelKind::kWhisper);
  EXPECT_EQ(c.modelType, "whisper");
}

TEST(SttInitResolve, AutoInitRules) {
  SttEngineConfig c;
  SoInitError e = Resolve({}, {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "an auto init needs modelDir");
  e = Resolve(Opts({{"modelDir", S("   ")}}), {}, &c);
  EXPECT_EQ(e.key, "modelDir");
  e = Resolve(Opts({{"modelDir", S("/no/such/stt/dir")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INIT_FAILED");
  // An unknown init mode is not read as auto.
  e = Resolve(Opts({{"initMode", S("manual")}, {"modelDir", S("/m")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "initMode");
  // An unknown model type is an invalid option before any directory is read.
  e = Resolve(Opts({{"modelDir", S("/no/such/stt/dir")}, {"modelType", S("not_a_real_model")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.message, "option 'modelType' must be " + sherpaonnx::SttModelKindChoices() + " (or auto)");
  // The option rows run before the model I/O: an invalid option wins over a missing directory.
  e = Resolve(Opts({{"modelDir", S("/no/such/stt/dir")}, {"numThreads", S("two")}}), {}, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "numThreads");
}

TEST(SttInitResolve, InvariantsOfAResolvedConfig) {
  SttEngineConfig c;
  ASSERT_FALSE(Resolve(Custom("transducer"), kTransducerPaths, &c).failed());
  EXPECT_EQ(sherpaonnx::SttEngineConfigInvariants(c), "");
  SttEngineConfig bad = c;
  bad.kind = SttModelKind::kUnknown;
  EXPECT_NE(sherpaonnx::SttEngineConfigInvariants(bad), "");
  bad = c;
  bad.numThreads = 0;
  EXPECT_NE(sherpaonnx::SttEngineConfigInvariants(bad).find("numThreads"), std::string::npos);
  bad = c;
  bad.provider = "";
  EXPECT_NE(sherpaonnx::SttEngineConfigInvariants(bad).find("provider"), std::string::npos);
}

TEST(SttInitResolve, LoadErrorKinds) {
  sherpaonnx::SttInitializeResult r;
  r.success = false;
  r.error = "boom";
  EXPECT_EQ(sherpaonnx::SttLoadError(r).kind, SoInitErrorKind::kLoad);
  r.providerFailed = true;
  EXPECT_EQ(sherpaonnx::SttLoadError(r).kind, SoInitErrorKind::kProvider);
  r.providerFailed = false;
  r.errorCode = "STT_OUT_OF_MEMORY";
  EXPECT_EQ(sherpaonnx::SttLoadError(r).kind, SoInitErrorKind::kOutOfMemory);
  r.errorCode = "STT_INVALID_ARGUMENT";
  EXPECT_EQ(sherpaonnx::SttLoadError(r).kind, SoInitErrorKind::kInvalidOption);
  r.errorCode = "";
  r.error = "";
  EXPECT_FALSE(sherpaonnx::SttLoadError(r).message.empty());
}

TEST(SttInitResolve, CodeRowOfEveryKind) {
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kInvalidOption), "STT_INVALID_ARGUMENT");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kModel), "STT_INIT_FAILED");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kDetect), "STT_INIT_FAILED");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kLoad), "STT_INIT_FAILED");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kOutOfMemory), "STT_OUT_OF_MEMORY");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kProvider), "STT_PROVIDER_FAILED");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kBusy), "STT_INSTANCE_BUSY");
  EXPECT_STREQ(kSttCodes.codeFor(SoInitErrorKind::kInstance), "STT_INSTANCE_NOT_FOUND");
}

// ---- text options: value and kind checks at resolve time (no load, nothing released) ----------------


TEST(SttInitResolve, ModelingUnitValuesAreChecked) {
  SttEngineConfig c;
  SoInitError e = Resolve(Custom("transducer", {{"modelingUnit", S("phone")}}), kTransducerPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelingUnit");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("STT_MODELING_UNIT_INVALID"), std::string::npos) << e.message;
  // A BPE unit needs a vocabulary: the option or the one of the model paths.
  e = Resolve(Custom("transducer", {{"modelingUnit", S("bpe")}}), kTransducerPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_NE(e.message.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << e.message;
  e = Resolve(Custom("transducer", {{"modelingUnit", S("cjkchar+bpe")}, {"bpeVocab", S("/m/b.vocab")}}),
              kTransducerPaths, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  OptionMap withVocab = kTransducerPaths;
  withVocab["bpeVocab"] = S("/m/b.vocab");
  e = Resolve(Custom("transducer", {{"modelingUnit", S("bpe")}}), withVocab, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  e = Resolve(Custom("transducer", {{"modelingUnit", S("cjkchar")}}), kTransducerPaths, &c);
  EXPECT_FALSE(e.failed()) << e.message;
}

TEST(SttInitResolve, HotwordsNeedASupportingKindAndAValidFile) {
  SttEngineConfig c;
  const std::string good = WriteHotwords("hello world\n");
  SoInitError e = Resolve(Custom("transducer", {{"hotwordsFile", S(good.c_str())}}), kTransducerPaths, &c);
  EXPECT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(c.hotwordsFile, good);
  // A kind without hotwords: the same file is an invalid option.
  e = Resolve(Custom("whisper", {{"hotwordsFile", S(good.c_str())}}), kWhisperPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "hotwordsFile");
  EXPECT_NE(e.message.find("STT_HOTWORDS_UNSUPPORTED"), std::string::npos) << e.message;
  // A file that is not usable.
  e = Resolve(Custom("transducer", {{"hotwordsFile", S("/nonexistent/hotwords.txt")}}), kTransducerPaths, &c);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "hotwordsFile");
  EXPECT_STREQ(kSttCodes.codeFor(e.kind), "STT_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("STT_HOTWORDS_FILE_INVALID"), std::string::npos) << e.message;
  fs::remove_all(fs::path(good).parent_path());
}

TEST(SttInitResolve, AKindWithoutAnOfflineConfigIsAnInvalidModelType) {
  SttEngineConfig c;
  const SoInitError e =
      Resolve(Custom("tone_ctc"), Opts({{"model", S("/m/m.onnx")}, {"ctcModel", S("/m/m.onnx")}, {"tokens", S("/m/t.txt")}}), &c);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << e.message;
  EXPECT_EQ(e.key, "modelType") << e.message;
  EXPECT_NE(e.message.find("Unsupported custom STT model kind"), std::string::npos) << e.message;
}
