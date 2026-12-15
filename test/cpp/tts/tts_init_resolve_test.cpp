// Host tests of the shared TTS init (ResolveTtsInit): the defaults, the option rows, the envelope,
// the model detection of an auto init per model family (the quantization included), the custom
// path validation, the lexicon mechanisms, acceptsText, the update of the noise / length scales
// and the error kinds (-> the TTS code row). Compiled with the model detect sources; no model is
// loaded.
#include "OptionMap.h"
#include "fake_onnx_model.h"
#include "sherpa-onnx-tts-codes.h"
#include "sherpa-onnx-tts-init-defaults.h"
#include "sherpa-onnx-tts-init.h"
#include "sherpa-onnx-model-path-fill.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using sherpaonnx::kTtsCodes;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveTtsInit;
using sherpaonnx::ResolveTtsParamsUpdate;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::TtsEngineConfig;
using sherpaonnx::TtsModelKind;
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

/** A model directory of empty files (the detection reads names; the ONNX files need no content). */
struct ModelDir {
  fs::path root;
  ModelDir(const std::string& name, const std::vector<std::string>& files) {
    root = fs::temp_directory_path() / ("tts_init_resolve_" + std::to_string(std::rand()));
    fs::create_directories(root / name);
    root /= name;
    for (const auto& f : files) std::ofstream(root / f) << "x";
  }
  ~ModelDir() { fs::remove_all(root.parent_path()); }
  std::string str() const { return root.string(); }
};

OptionMap Auto(const ModelDir& dir, std::initializer_list<std::pair<const char*, OptionValue>> extra = {},
               const char* type = "auto") {
  OptionMap m = Opts(extra);
  m["initMode"] = S("auto");
  m["modelDir"] = S(dir.str().c_str());
  m["modelType"] = S(type);
  return m;
}

OptionMap Custom(const char* type, std::initializer_list<std::pair<const char*, OptionValue>> extra = {}) {
  OptionMap m = Opts(extra);
  m["initMode"] = S("custom");
  m["modelType"] = S(type);
  return m;
}

/** One model family: its directory name and files, and a complete custom path map. */
struct Family {
  const char* type;
  TtsModelKind kind;
  const char* dirName;
  std::vector<std::string> files;
  OptionMap customPaths;
  bool acceptsTextWithoutLexicon;
};

const std::vector<Family>& Families() {
  static const std::vector<Family> families = {
      {"vits", TtsModelKind::kVits, "vits-piper-en", {"model.onnx", "tokens.txt"},
       Opts({{"ttsModel", S("/m/model.onnx")}, {"tokens", S("/m/tokens.txt")}}), false},
      {"matcha", TtsModelKind::kMatcha, "matcha-icefall-en",
       {"acoustic_model.onnx", "vocos.onnx", "tokens.txt"},
       Opts({{"acousticModel", S("/m/a.onnx")}, {"vocoder", S("/m/v.onnx")}, {"tokens", S("/m/tokens.txt")}}), false},
      {"kokoro", TtsModelKind::kKokoro, "kokoro-en", {"model.onnx", "voices.bin", "tokens.txt"},
       Opts({{"ttsModel", S("/m/model.onnx")}, {"voices", S("/m/voices.bin")}, {"tokens", S("/m/tokens.txt")}}), false},
      {"kitten", TtsModelKind::kKitten, "kitten-nano", {"model.onnx", "voices.bin", "tokens.txt"},
       Opts({{"ttsModel", S("/m/model.onnx")}, {"voices", S("/m/voices.bin")}, {"tokens", S("/m/tokens.txt")}}), false},
      {"zipvoice", TtsModelKind::kZipvoice, "zipvoice-zh-en",
       {"encoder.onnx", "decoder.onnx", "vocos.onnx", "tokens.txt"},
       Opts({{"encoder", S("/m/e.onnx")}, {"decoder", S("/m/d.onnx")}, {"vocoder", S("/m/v.onnx")},
             {"tokens", S("/m/tokens.txt")}}),
       false},
      {"pocket", TtsModelKind::kPocket, "pocket-tts",
       {"lm_flow.onnx", "lm_main.onnx", "encoder.onnx", "decoder.onnx", "text_conditioner.onnx", "vocab.json",
        "token_scores.json"},
       Opts({{"lmFlow", S("/m/f.onnx")}, {"lmMain", S("/m/m.onnx")}, {"encoder", S("/m/e.onnx")},
             {"decoder", S("/m/d.onnx")}, {"textConditioner", S("/m/t.onnx")}, {"vocabJson", S("/m/vocab.json")},
             {"tokenScoresJson", S("/m/ts.json")}}),
       true},
      {"supertonic", TtsModelKind::kSupertonic, "supertonic-tts",
       {"duration_predictor.onnx", "text_encoder.onnx", "vector_estimator.onnx", "vocoder.onnx", "tts.json",
        "unicode_indexer.bin", "voice.bin"},
       Opts({{"durationPredictor", S("/m/dp.onnx")}, {"textEncoder", S("/m/te.onnx")},
             {"vectorEstimator", S("/m/ve.onnx")}, {"vocoder", S("/m/v.onnx")}, {"ttsJson", S("/m/tts.json")},
             {"unicodeIndexer", S("/m/u.bin")}, {"voiceStyle", S("/m/voice.bin")}}),
       true},
  };
  return families;
}

}  // namespace

// The init level silenceScale of the request is what the resolved engine config carries into the
// upstream OfflineTtsConfig (FillOfflineTtsConfig reads TtsEngineConfig::silenceScale), on a custom
// and an auto init, through the typed option map both platforms build.
TEST(TtsInitResolve, SilenceScaleReachesTheEngineConfig) {
  const Family& f = Families().front();
  OptionMap options = Custom(f.type);
  options["silenceScale"] = OptionValue::Number(3.0);
  TtsEngineConfig custom;
  SoInitError e = ResolveTtsInit(options, f.customPaths, &custom);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FLOAT_EQ(custom.silenceScale, 3.0f);

  ModelDir dir(f.dirName, f.files);
  OptionMap autoOptions = Auto(dir);
  autoOptions["silenceScale"] = OptionValue::Number(0.5);
  TtsEngineConfig autoCfg;
  e = ResolveTtsInit(autoOptions, {}, &autoCfg);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FLOAT_EQ(autoCfg.silenceScale, 0.5f);
}

// The defaults, per model family, through a custom and an auto init.
TEST(TtsInitResolve, DefaultsPerFamily) {
  for (const Family& f : Families()) {
    SCOPED_TRACE(f.type);
    TtsEngineConfig custom;
    SoInitError e = ResolveTtsInit(Custom(f.type), f.customPaths, &custom);
    ASSERT_FALSE(e.failed()) << e.message;
    EXPECT_EQ(custom.kind, f.kind);
    EXPECT_EQ(custom.numThreads, f.kind == TtsModelKind::kZipvoice ? 1 : 2);
    EXPECT_EQ(custom.provider, "cpu");
    EXPECT_FALSE(custom.debug);
    EXPECT_EQ(custom.maxNumSentences, 1);
    EXPECT_FLOAT_EQ(custom.silenceScale, 0.2f);
    EXPECT_FLOAT_EQ(custom.noiseScale, 0.667f);
    EXPECT_FLOAT_EQ(custom.noiseScaleW, 0.8f);
    EXPECT_FLOAT_EQ(custom.lengthScale, 1.0f);
    EXPECT_EQ(custom.ruleFsts, "");
    EXPECT_EQ(custom.ruleFars, "");
    EXPECT_EQ(custom.modelDir, "custom");
    ASSERT_EQ(custom.detectedModels.size(), 1u);
    EXPECT_EQ(custom.detectedModels[0].type, f.type);
    EXPECT_EQ(custom.acceptsText, f.acceptsTextWithoutLexicon);

    ModelDir dir(f.dirName, f.files);
    TtsEngineConfig autoCfg;
    e = ResolveTtsInit(Auto(dir), {}, &autoCfg);
    ASSERT_FALSE(e.failed()) << e.message;
    EXPECT_EQ(autoCfg.kind, f.kind);
    EXPECT_EQ(autoCfg.numThreads, f.kind == TtsModelKind::kZipvoice ? 1 : 2);
    EXPECT_EQ(autoCfg.modelDir, dir.str());
    ASSERT_FALSE(autoCfg.detectedModels.empty());
    EXPECT_EQ(autoCfg.detectedModels[0].type, f.type);
    EXPECT_EQ(autoCfg.acceptsText, f.acceptsTextWithoutLexicon);
    // The same explicit model type resolves to the same kind.
    TtsEngineConfig explicitType;
    ASSERT_FALSE(ResolveTtsInit(Auto(dir, {}, f.type), {}, &explicitType).failed());
    EXPECT_EQ(explicitType.kind, f.kind);
  }
}

TEST(TtsInitResolve, OptionRows) {
  struct Row {
    const char* name;
    OptionMap options;
    std::function<void(const TtsEngineConfig&)> check;  // null: an invalid option naming `key`
    const char* key;
  };
  const OptionMap vits = Families()[0].customPaths;
  const std::vector<Row> rows = {
      {"set values",
       Custom("vits", {{"numThreads", N(4)}, {"provider", S(" nnapi ")}, {"debug", B(true)},
                       {"maxNumSentences", N(3)}, {"silenceScale", N(0.5)}, {"noiseScale", N(0.3)},
                       {"noiseScaleW", N(0.4)}, {"lengthScale", N(1.4)}, {"ruleFsts", S(" a.fst ")},
                       {"ruleFars", S("b.far")}}),
       [](const TtsEngineConfig& c) {
         EXPECT_EQ(c.numThreads, 4);
         EXPECT_EQ(c.provider, "nnapi");
         EXPECT_TRUE(c.debug);
         EXPECT_EQ(c.maxNumSentences, 3);
         EXPECT_FLOAT_EQ(c.silenceScale, 0.5f);
         EXPECT_FLOAT_EQ(c.noiseScale, 0.3f);
         EXPECT_FLOAT_EQ(c.noiseScaleW, 0.4f);
         EXPECT_FLOAT_EQ(c.lengthScale, 1.4f);
         EXPECT_EQ(c.ruleFsts, "a.fst");
         EXPECT_EQ(c.ruleFars, "b.far");
       },
       ""},
      {"counts below 1 take the default",
       Custom("vits", {{"numThreads", N(0)}, {"maxNumSentences", N(-3)}}),
       [](const TtsEngineConfig& c) {
         EXPECT_EQ(c.numThreads, 2);
         EXPECT_EQ(c.maxNumSentences, 1);
       },
       ""},
      {"range edges are kept",
       Custom("vits", {{"silenceScale", N(0.01)}, {"noiseScale", N(0)}, {"lengthScale", N(0.001)}}),
       [](const TtsEngineConfig& c) {
         EXPECT_FLOAT_EQ(c.silenceScale, 0.01f);
         EXPECT_FLOAT_EQ(c.noiseScale, 0.f);
         EXPECT_FLOAT_EQ(c.lengthScale, 0.001f);
       },
       ""},
      {"silenceScale 10 is kept", Custom("vits", {{"silenceScale", N(10)}}),
       [](const TtsEngineConfig& c) { EXPECT_FLOAT_EQ(c.silenceScale, 10.f); }, ""},
      {"silenceScale 0", Custom("vits", {{"silenceScale", N(0)}}), nullptr, "silenceScale"},
      {"silenceScale 0.009", Custom("vits", {{"silenceScale", N(0.009)}}), nullptr, "silenceScale"},
      {"silenceScale 10.5", Custom("vits", {{"silenceScale", N(10.5)}}), nullptr, "silenceScale"},
      {"lengthScale 0", Custom("vits", {{"lengthScale", N(0)}}), nullptr, "lengthScale"},
      {"blank provider and rule files take the default",
       Custom("vits", {{"provider", S("   ")}, {"ruleFsts", S(" ")}}),
       [](const TtsEngineConfig& c) {
         EXPECT_EQ(c.provider, "cpu");
         EXPECT_EQ(c.ruleFsts, "");
       },
       ""},
      {"numThreads 1.5", Custom("vits", {{"numThreads", N(1.5)}}), nullptr, "numThreads"},
      {"numThreads NaN", Custom("vits", {{"numThreads", N(kNaN)}}), nullptr, "numThreads"},
      {"numThreads as text", Custom("vits", {{"numThreads", S("2")}}), nullptr, "numThreads"},
      {"debug as number", Custom("vits", {{"debug", N(1)}}), nullptr, "debug"},
      {"silenceScale -1", Custom("vits", {{"silenceScale", N(-1)}}), nullptr, "silenceScale"},
      {"silenceScale infinite", Custom("vits", {{"silenceScale", N(kInf)}}), nullptr, "silenceScale"},
      {"noiseScale -0.1", Custom("vits", {{"noiseScale", N(-0.1)}}), nullptr, "noiseScale"},
      {"noiseScaleW as bool", Custom("vits", {{"noiseScaleW", B(true)}}), nullptr, "noiseScaleW"},
      {"lengthScale -2", Custom("vits", {{"lengthScale", N(-2)}}), nullptr, "lengthScale"},
      {"maxNumSentences 2.5", Custom("vits", {{"maxNumSentences", N(2.5)}}), nullptr, "maxNumSentences"},
      {"provider as number", Custom("vits", {{"provider", N(3)}}), nullptr, "provider"},
      {"ruleFsts as bool", Custom("vits", {{"ruleFsts", B(false)}}), nullptr, "ruleFsts"},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(row.name);
    TtsEngineConfig c;
    const SoInitError e = ResolveTtsInit(row.options, vits, &c);
    if (row.check) {
      ASSERT_FALSE(e.failed()) << e.message;
      row.check(c);
    } else {
      ASSERT_TRUE(e.failed());
      EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
      EXPECT_EQ(e.key, row.key);
      EXPECT_NE(e.message.find(std::string("'") + row.key + "'"), std::string::npos) << e.message;
      EXPECT_STREQ(kTtsCodes.codeFor(e.kind), "TTS_INVALID_ARGUMENT");
    }
  }
}

// Zipvoice runs with one thread whatever numThreads says (its three models set the peak memory).
TEST(TtsInitResolve, ZipvoiceForcesOneThread) {
  const Family& f = Families()[4];
  TtsEngineConfig c;
  ASSERT_FALSE(ResolveTtsInit(Custom("zipvoice", {{"numThreads", N(6)}}), f.customPaths, &c).failed());
  EXPECT_EQ(c.numThreads, 1);
}

TEST(TtsInitResolve, EnvelopeAndKindErrors) {
  const OptionMap vits = Families()[0].customPaths;
  struct Row {
    const char* name;
    OptionMap options;
    OptionMap paths;
    SoInitErrorKind kind;
    const char* key;
    const char* messagePart;
  };
  ModelDir dir("vits-x", {"model.onnx", "tokens.txt"});
  const std::vector<Row> rows = {
      {"unknown initMode", Opts({{"initMode", S("both")}}), {}, SoInitErrorKind::kInvalidOption, "initMode",
       "'auto' or 'custom'"},
      {"auto without modelDir", Opts({{"initMode", S("auto")}}), {}, SoInitErrorKind::kInvalidOption, "modelDir",
       "needs modelDir"},
      {"unknown model type", Auto(dir, {}, "tacotron"), {}, SoInitErrorKind::kInvalidOption, "modelType",
       "vits, matcha, kokoro, kitten, pocket, zipvoice or supertonic (or auto)"},
      {"custom unknown model type", Custom("tacotron"), vits, SoInitErrorKind::kInvalidOption, "modelType",
       "vits, matcha, kokoro, kitten, pocket, zipvoice or supertonic"},
      {"custom without a concrete type", Custom("auto"), vits, SoInitErrorKind::kInvalidOption, "modelType",
       "needs a concrete modelType"},
      {"custom without paths", Custom("vits"), {}, SoInitErrorKind::kInvalidOption, "modelPaths", "needs modelPaths"},
      {"custom missing keys", Custom("kokoro"), Opts({{"ttsModel", S("/m/m.onnx")}}), SoInitErrorKind::kInvalidOption,
       "modelPaths", "Kokoro: missing required paths in modelPaths: tokens, voices"},
      {"custom rejects lexicon", Custom("vits", {{"lexicon", S("/l.txt")}}), vits, SoInitErrorKind::kInvalidOption,
       "lexicon", "use modelPaths.lexicon"},
      {"custom rejects lexiconLanguageId", Custom("vits", {{"lexiconLanguageId", S("en")}}), vits,
       SoInitErrorKind::kInvalidOption, "lexiconLanguageId", "only supported for initMode auto"},
      {"lexicon and language", Auto(dir, {{"lexicon", S("/l.txt")}, {"lexiconLanguageId", S("en")}}), {},
       SoInitErrorKind::kInvalidOption, "lexicon", "cannot be combined"},
      {"modelType as number", Opts({{"modelType", N(1)}}), {}, SoInitErrorKind::kInvalidOption, "modelType",
       "must be a string"},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(row.name);
    TtsEngineConfig c;
    const SoInitError e = ResolveTtsInit(row.options, row.paths, &c);
    ASSERT_TRUE(e.failed());
    EXPECT_EQ(e.kind, row.kind) << e.message;
    EXPECT_EQ(e.key, row.key);
    EXPECT_NE(e.message.find(row.messagePart), std::string::npos) << e.message;
  }
}

TEST(TtsInitResolve, AutoDetectFailuresAreDetectErrors) {
  TtsEngineConfig c;
  SoInitError e = ResolveTtsInit(Opts({{"initMode", S("auto")}, {"modelDir", S("/no/such/dir")}}), {}, &c);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
  EXPECT_STREQ(kTtsCodes.codeFor(e.kind), "TTS_INIT_FAILED");
  ModelDir empty("nothing-here", {"readme.txt"});
  e = ResolveTtsInit(Auto(empty), {}, &c);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kDetect);
}

// A ZipVoice distill pack (encoder and decoder, no vocoder) is decided from the files before any
// engine is built, with its specific message: by the detection of an auto init (TTS_INIT_FAILED)
// and for custom paths (an invalid option, TTS_INVALID_ARGUMENT).
TEST(TtsInitResolve, ZipvoiceDistillWithoutVocoderNamesTheCause) {
  const char* cause = "Zipvoice distill variant (no vocoder) is not supported";
  ModelDir dir("sherpa-onnx-zipvoice-distill-int8-zh-en-emilia", {"encoder.onnx", "decoder.onnx", "tokens.txt"});
  for (const char* type : {"auto", "zipvoice"}) {
    SCOPED_TRACE(type);
    TtsEngineConfig c;
    const SoInitError e = ResolveTtsInit(Auto(dir, {}, type), {}, &c);
    ASSERT_TRUE(e.failed());
    EXPECT_NE(e.message.find(cause), std::string::npos) << e.message;
    EXPECT_STREQ(kTtsCodes.codeFor(e.kind), "TTS_INIT_FAILED");
  }
  TtsEngineConfig c;
  const SoInitError custom = ResolveTtsInit(
      Custom("zipvoice"),
      Opts({{"encoder", S("/m/e.onnx")}, {"decoder", S("/m/d.onnx")}, {"tokens", S("/m/tokens.txt")}}), &c);
  ASSERT_TRUE(custom.failed());
  EXPECT_NE(custom.message.find(cause), std::string::npos) << custom.message;
  EXPECT_EQ(custom.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(custom.key, "modelPaths");
  EXPECT_STREQ(kTtsCodes.codeFor(custom.kind), "TTS_INVALID_ARGUMENT");
  // Without encoder and decoder either, it is the plain missing-keys message.
  const SoInitError bare = ResolveTtsInit(Custom("zipvoice"), Opts({{"tokens", S("/m/tokens.txt")}}), &c);
  ASSERT_TRUE(bare.failed());
  EXPECT_EQ(bare.message.find(cause), std::string::npos) << bare.message;
}

// The quantization of an auto init reaches the detection: the int8 file of the pack is chosen.
TEST(TtsInitResolve, QuantizationReachesTheDetection) {
  ModelDir dir("vits-quant", {"model.onnx", "model.int8.onnx", "tokens.txt"});
  TtsEngineConfig plain;
  TtsEngineConfig int8;
  ASSERT_FALSE(ResolveTtsInit(Auto(dir), {}, &plain).failed());
  ASSERT_FALSE(ResolveTtsInit(Auto(dir, {{"quantization", S(" int8 ")}}), {}, &int8).failed());
  EXPECT_NE(plain.paths.ttsModel.find("model.onnx"), std::string::npos);
  EXPECT_EQ(plain.paths.ttsModel.find("int8"), std::string::npos) << plain.paths.ttsModel;
  EXPECT_NE(int8.paths.ttsModel.find("model.int8.onnx"), std::string::npos) << int8.paths.ttsModel;
}

// Lexicon mechanisms: the pack's own, a language id, an explicit file, the Zipvoice join.
TEST(TtsInitResolve, LexiconMechanisms) {
  // A model kind that loads one lexicon takes the first sorted, a language id picks one.
  ModelDir kokoro("kokoro-multi", {"model.onnx", "voices.bin", "tokens.txt", "lexicon-us-en.txt", "lexicon-zh.txt"});
  TtsEngineConfig c;
  ASSERT_FALSE(ResolveTtsInit(Auto(kokoro), {}, &c).failed());
  EXPECT_FALSE(c.paths.lexicon.empty());
  EXPECT_EQ(c.paths.lexicon.find(','), std::string::npos);
  EXPECT_TRUE(c.acceptsText);
  ASSERT_FALSE(ResolveTtsInit(Auto(kokoro, {{"lexiconLanguageId", S("zh")}}), {}, &c).failed());
  EXPECT_NE(c.paths.lexicon.find("lexicon-zh.txt"), std::string::npos) << c.paths.lexicon;
  EXPECT_EQ(c.lexiconLanguageId, "zh");

  // An id the pack does not hold is an invalid option naming the id.
  SoInitError e = ResolveTtsInit(Auto(kokoro, {{"lexiconLanguageId", S("xx")}}), {}, &c);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "lexiconLanguageId");
  EXPECT_NE(e.message.find("'xx' not found in detected lexiconLanguages"), std::string::npos) << e.message;

  // An explicit lexicon replaces the pack's; a list is joined as given for the kinds that read several.
  ASSERT_FALSE(ResolveTtsInit(Auto(kokoro, {{"lexicon", S(" /l/a.txt,/l/b.txt ")}}), {}, &c).failed());
  EXPECT_EQ(c.paths.lexicon, "/l/a.txt,/l/b.txt");
  EXPECT_TRUE(c.acceptsText);

  // VITS loads one lexicon: a list is invalid. Pocket and Supertonic have none.
  ModelDir vits("vits-lex", {"model.onnx", "tokens.txt"});
  e = ResolveTtsInit(Auto(vits, {{"lexicon", S("/l/a.txt,/l/b.txt")}}), {}, &c);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "lexicon");
  EXPECT_NE(e.message.find("single lexicon"), std::string::npos) << e.message;
  for (const char* type : {"pocket", "supertonic"}) {
    for (const Family& f : Families()) {
      if (std::string(f.type) != type) continue;
      ModelDir dir(f.dirName, f.files);
      e = ResolveTtsInit(Auto(dir, {{"lexicon", S("/l/a.txt")}}), {}, &c);
      ASSERT_TRUE(e.failed()) << type;
      EXPECT_EQ(e.key, "lexicon");
      EXPECT_NE(e.message.find("no lexicon"), std::string::npos) << e.message;
    }
  }

  // ZipVoice is bilingual: without a language id every lexicon of the pack is joined with ','.
  ModelDir zip("zipvoice-two", {"encoder.onnx", "decoder.onnx", "vocos.onnx", "tokens.txt", "lexicon.txt",
                                "lexicon-en-us.txt"});
  ASSERT_FALSE(ResolveTtsInit(Auto(zip), {}, &c).failed());
  EXPECT_NE(c.paths.lexicon.find(','), std::string::npos) << c.paths.lexicon;
  EXPECT_NE(c.paths.lexicon.find("lexicon-en-us.txt"), std::string::npos);
  ASSERT_FALSE(ResolveTtsInit(Auto(zip, {{"lexiconLanguageId", S("en-us")}}), {}, &c).failed());
  EXPECT_EQ(c.paths.lexicon.find(','), std::string::npos) << c.paths.lexicon;
}

// acceptsText: a lexicon loaded, Pocket / Supertonic, or a VITS model whose metadata says the
// frontend is characters; nothing else.
TEST(TtsInitResolve, AcceptsTextRule) {
  // VITS without a lexicon and with an unreadable / plain model: no text.
  ModelDir plain("vits-plain", {"model.onnx", "tokens.txt"});
  TtsEngineConfig c;
  ASSERT_FALSE(ResolveTtsInit(Auto(plain), {}, &c).failed());
  EXPECT_FALSE(c.acceptsText);
  // The same pack with a lexicon.
  ModelDir lexicon("vits-lexicon", {"model.onnx", "tokens.txt", "lexicon.txt"});
  ASSERT_FALSE(ResolveTtsInit(Auto(lexicon), {}, &c).failed());
  EXPECT_TRUE(c.acceptsText);
  // A VITS model declaring frontend == characters takes text without a lexicon.
  ModelDir characters("vits-characters", {"tokens.txt"});
  fake_onnx::WriteFile(characters.root / "model.onnx", fake_onnx::FakeOnnxModel({{"frontend", "characters"}}));
  ASSERT_FALSE(ResolveTtsInit(Auto(characters), {}, &c).failed());
  EXPECT_TRUE(c.acceptsText);
  // An explicit lexicon on the plain pack accepts text; a custom init names it in modelPaths.
  ASSERT_FALSE(ResolveTtsInit(Auto(plain, {{"lexicon", S("/l/x.txt")}}), {}, &c).failed());
  EXPECT_TRUE(c.acceptsText);
  OptionMap paths = Families()[0].customPaths;
  ASSERT_FALSE(ResolveTtsInit(Custom("vits"), paths, &c).failed());
  EXPECT_FALSE(c.acceptsText);
  paths["lexicon"] = S("/l/x.txt");
  ASSERT_FALSE(ResolveTtsInit(Custom("vits"), paths, &c).failed());
  EXPECT_TRUE(c.acceptsText);
  EXPECT_EQ(c.paths.lexicon, "/l/x.txt");
}

TEST(TtsInitResolve, ErrorKindsMapToTheCodeRow) {
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kInvalidOption), "TTS_INVALID_ARGUMENT");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kModel), "TTS_INIT_FAILED");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kDetect), "TTS_INIT_FAILED");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kLoad), "TTS_INIT_FAILED");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kOutOfMemory), "TTS_OUT_OF_MEMORY");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kProvider), "TTS_PROVIDER_FAILED");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kBusy), "TTS_INSTANCE_BUSY");
  EXPECT_STREQ(kTtsCodes.codeFor(SoInitErrorKind::kInstance), "TTS_INSTANCE_NOT_FOUND");
  sherpaonnx::TtsInitializeResult oom;
  oom.outOfMemory = true;
  oom.error = "no memory";
  EXPECT_EQ(sherpaonnx::TtsLoadError(oom).kind, SoInitErrorKind::kOutOfMemory);
  sherpaonnx::TtsInitializeResult provider;
  provider.providerFailed = true;
  EXPECT_EQ(sherpaonnx::TtsLoadError(provider).kind, SoInitErrorKind::kProvider);
  sherpaonnx::TtsInitializeResult plain;
  const SoInitError load = sherpaonnx::TtsLoadError(plain);
  EXPECT_EQ(load.kind, SoInitErrorKind::kLoad);
  EXPECT_EQ(load.message, "TTS engine load failed");
}

// updateTtsParams: absent clears the option, NaN keeps the running value, a number sets it; every
// other request value (paths, lexicon, threads) resolves again unchanged.
TEST(TtsInitResolve, ParamsUpdateKeepsTheRequest) {
  ModelDir dir("vits-update", {"model.onnx", "tokens.txt", "lexicon.txt"});
  TtsEngineConfig base;
  ASSERT_FALSE(ResolveTtsInit(Auto(dir, {{"noiseScale", N(0.3)}, {"lengthScale", N(1.2)}, {"numThreads", N(3)},
                                         {"quantization", S("")}}),
                              {}, &base)
                   .failed());
  EXPECT_FLOAT_EQ(base.noiseScale, 0.3f);

  TtsEngineConfig next;
  // All three NaN: nothing changes.
  SoInitError e = ResolveTtsParamsUpdate(
      base, Opts({{"noiseScale", N(kNaN)}, {"noiseScaleW", N(kNaN)}, {"lengthScale", N(kNaN)}}), &next);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FLOAT_EQ(next.noiseScale, 0.3f);
  EXPECT_FLOAT_EQ(next.noiseScaleW, 0.8f);
  EXPECT_FLOAT_EQ(next.lengthScale, 1.2f);
  EXPECT_EQ(next.numThreads, 3);
  EXPECT_EQ(next.paths.lexicon, base.paths.lexicon);
  EXPECT_EQ(next.modelDir, base.modelDir);
  // A number sets, an absent key clears back to the default.
  e = ResolveTtsParamsUpdate(base, Opts({{"noiseScale", N(0.9)}, {"noiseScaleW", N(kNaN)}}), &next);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_FLOAT_EQ(next.noiseScale, 0.9f);
  EXPECT_FLOAT_EQ(next.lengthScale, 1.0f);
  // The next update starts from the merged request.
  TtsEngineConfig third;
  ASSERT_FALSE(ResolveTtsParamsUpdate(next, Opts({{"noiseScale", N(kNaN)}, {"lengthScale", N(1.5)}}), &third).failed());
  EXPECT_FLOAT_EQ(third.noiseScale, 0.9f);
  EXPECT_FLOAT_EQ(third.lengthScale, 1.5f);
  // A wrongly typed or invalid override names its key.
  e = ResolveTtsParamsUpdate(base, Opts({{"noiseScale", S("loud")}}), &next);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "noiseScale");
  e = ResolveTtsParamsUpdate(base, Opts({{"lengthScale", N(-1)}}), &next);
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.key, "lengthScale");
}

// A custom init built from the paths a detect returned resolves to the same engine as the auto
// init of the folder (same paths, same acceptsText). Opt-in with a real folder:
// SHERPA_TTS_DIR=<model folder> (e.g. the bundled vits-piper-en_US-lessac-low).
TEST(TtsHost, CustomInitFromDetectedPathsMatchesTheAutoInit) {
  const std::string dir = (std::getenv("SHERPA_TTS_DIR") ? std::getenv("SHERPA_TTS_DIR") : "");
  if (dir.empty()) GTEST_SKIP() << "Set SHERPA_TTS_DIR to a TTS model folder";
  sherpaonnx::OptionMap autoOptions;
  autoOptions["initMode"] = sherpaonnx::OptionValue::String("auto");
  autoOptions["modelDir"] = sherpaonnx::OptionValue::String(dir);
  autoOptions["modelType"] = sherpaonnx::OptionValue::String("vits");
  sherpaonnx::TtsEngineConfig autoConfig;
  ASSERT_FALSE(sherpaonnx::ResolveTtsInit(autoOptions, {}, &autoConfig).failed());

  const sherpaonnx::TtsDetectResult detect = sherpaonnx::DetectTtsModel(dir, std::nullopt, "vits", "");
  ASSERT_TRUE(detect.ok) << detect.error;
  sherpaonnx::OptionMap customOptions;
  customOptions["initMode"] = sherpaonnx::OptionValue::String("custom");
  customOptions["modelType"] = sherpaonnx::OptionValue::String("vits");
  sherpaonnx::OptionMap paths;
  for (const auto& [key, value] : sherpaonnx::TtsModelPathsToStringMap(detect.paths)) {
    paths[key] = sherpaonnx::OptionValue::String(value);
  }
  sherpaonnx::TtsEngineConfig customConfig;
  ASSERT_FALSE(sherpaonnx::ResolveTtsInit(customOptions, paths, &customConfig).failed());
  EXPECT_EQ(customConfig.paths.ttsModel, autoConfig.paths.ttsModel);
  EXPECT_EQ(customConfig.paths.lexicon, autoConfig.paths.lexicon);
  EXPECT_EQ(customConfig.acceptsText, autoConfig.acceptsText) << customConfig.acceptsTextReadError;
}
