// Host tests of the shared TTS generation options (ResolveTtsGenerationOptions): the defaults, the
// scalar rules, `lang` over `extra.lang`, `extra` numbers and booleans as text, the silence
// scale on every path, the model type policy and the options of the engine call.
#include "OptionMap.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-generation-options.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>

using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ResolveTtsGenerationOptions;
using sherpaonnx::TtsGenerationError;
using sherpaonnx::TtsGenerationMode;
using sherpaonnx::TtsGenerationOptions;
using sherpaonnx::TtsModelKind;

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

TtsGenerationError Resolve(const OptionMap& options, const OptionMap& extra = {},
                           TtsModelKind kind = TtsModelKind::kVits,
                           TtsGenerationMode mode = TtsGenerationMode::kBatch, TtsGenerationOptions* out = nullptr) {
  TtsGenerationOptions local;
  return ResolveTtsGenerationOptions(options, extra, kind, mode, out != nullptr ? out : &local);
}

}  // namespace

TEST(TtsGenerationOptions, Defaults) {
  TtsGenerationOptions g;
  const TtsGenerationError e = Resolve({}, {}, TtsModelKind::kVits, TtsGenerationMode::kBatch, &g);
  ASSERT_FALSE(e.failed()) << e.message;
  EXPECT_EQ(g.sid, 0);
  EXPECT_FLOAT_EQ(g.speed, 1.0f);
  EXPECT_FLOAT_EQ(g.silenceScale, 0.2f);
  EXPECT_FALSE(g.silenceScaleSet);
  EXPECT_FALSE(g.applyNumSteps);
  EXPECT_EQ(g.numSteps, 5);
  EXPECT_FALSE(g.hasVoiceClone());
  EXPECT_TRUE(g.extra.empty());
  EXPECT_FALSE(g.hasPhonemeInput());
  // Nothing set: the plain engine path.
  EXPECT_FALSE(sherpaonnx::MakeTtsVoiceCloneOptions(g, 0.2f).has_value());
}

TEST(TtsGenerationOptions, SetValuesAndScalarRules) {
  TtsGenerationOptions g;
  ASSERT_FALSE(Resolve(Opts({{"sid", N(3)}, {"speed", N(1.25)}, {"silenceScale", N(0.5)}, {"numSteps", N(8)}}), {},
                       TtsModelKind::kSupertonic, TtsGenerationMode::kBatch, &g)
                   .failed());
  EXPECT_EQ(g.sid, 3);
  EXPECT_FLOAT_EQ(g.speed, 1.25f);
  EXPECT_FLOAT_EQ(g.silenceScale, 0.5f);
  EXPECT_TRUE(g.silenceScaleSet);
  EXPECT_TRUE(g.applyNumSteps);
  EXPECT_EQ(g.numSteps, 8);

  struct Row {
    const char* name;
    OptionMap options;
    const char* key;
  };
  const Row rows[] = {
      {"sid 1.5", Opts({{"sid", N(1.5)}}), "sid"},
      {"sid as text", Opts({{"sid", S("1")}}), "sid"},
      {"speed NaN", Opts({{"speed", N(kNaN)}}), "speed"},
      {"speed infinite", Opts({{"speed", N(kInf)}}), "speed"},
      {"speed negative", Opts({{"speed", N(-1)}}), "speed"},
      {"silenceScale negative", Opts({{"silenceScale", N(-0.1)}}), "silenceScale"},
      {"silenceScale as bool", Opts({{"silenceScale", B(true)}}), "silenceScale"},
      {"numSteps 2.5", Opts({{"numSteps", N(2.5)}}), "numSteps"},
      {"numSteps negative", Opts({{"numSteps", N(-1)}}), "numSteps"},
      {"numSteps zero", Opts({{"numSteps", N(0)}}), "numSteps"},
      {"speed zero", Opts({{"speed", N(0)}}), "speed"},
      {"silenceScale zero", Opts({{"silenceScale", N(0)}}), "silenceScale"},
      {"silenceScale too small", Opts({{"silenceScale", N(0.005)}}), "silenceScale"},
      {"silenceScale too large", Opts({{"silenceScale", N(10.5)}}), "silenceScale"},
      {"lang as number", Opts({{"lang", N(1)}}), "lang"},
      {"referenceAudioBufferId as number", Opts({{"referenceAudioBufferId", N(1)}}), "referenceAudioBufferId"},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(row.name);
    const TtsGenerationError e = Resolve(row.options);
    ASSERT_TRUE(e.failed());
    EXPECT_EQ(e.code, "TTS_INVALID_ARGUMENT");
    EXPECT_NE(e.message.find(std::string("'") + row.key + "'"), std::string::npos) << e.message;
  }
}

// The silence scale is applied on every path the caller set it on; unset follows the engine.
TEST(TtsGenerationOptions, SilenceScaleOnEveryPath) {
  TtsGenerationOptions g;
  ASSERT_FALSE(Resolve(Opts({{"silenceScale", N(0.7)}}), {}, TtsModelKind::kVits, TtsGenerationMode::kBatch, &g).failed());
  auto vo = sherpaonnx::MakeTtsVoiceCloneOptions(g, 0.3f);
  ASSERT_TRUE(vo.has_value());  // not the plain path: the value is applied
  EXPECT_FLOAT_EQ(vo->silence_scale, 0.7f);
  EXPECT_TRUE(vo->apply_silence_scale);

  // With a clone the engine level is the default of an unset value.
  TtsGenerationOptions clone;
  ASSERT_FALSE(Resolve(Opts({{"referenceAudioBufferId", S("aud_off_1")}, {"referenceText", S("hi")}}), {},
                       TtsModelKind::kPocket, TtsGenerationMode::kBatch, &clone)
                   .failed());
  vo = sherpaonnx::MakeTtsVoiceCloneOptions(clone, 0.35f);
  ASSERT_TRUE(vo.has_value());
  EXPECT_FLOAT_EQ(vo->silence_scale, 0.35f);
  EXPECT_FALSE(vo->apply_silence_scale);
  EXPECT_EQ(vo->reference_text, "hi");
  EXPECT_EQ(vo->num_steps, 5);
}

TEST(TtsGenerationOptions, LangWinsOverExtraOnEveryPath) {
  TtsGenerationOptions g;
  ASSERT_FALSE(Resolve(Opts({{"lang", S(" de ")}}), Opts({{"lang", S("en")}, {"style", S("calm")}}),
                       TtsModelKind::kVits, TtsGenerationMode::kBatch, &g)
                   .failed());
  EXPECT_EQ(g.extra.at("lang"), "de");
  EXPECT_EQ(g.extra.at("style"), "calm");
  // The clone path takes the same merge (it dropped the top-level lang before).
  TtsGenerationOptions clone;
  ASSERT_FALSE(Resolve(Opts({{"lang", S("fr")}, {"referenceAudioBufferId", S("aud_off_1")}}),
                       Opts({{"lang", S("en")}}), TtsModelKind::kPocket, TtsGenerationMode::kBatch, &clone)
                   .failed());
  EXPECT_EQ(clone.extra.at("lang"), "fr");
  auto vo = sherpaonnx::MakeTtsVoiceCloneOptions(clone, 0.2f);
  ASSERT_TRUE(vo.has_value());
  EXPECT_EQ(vo->extra.at("lang"), "fr");
  // A blank lang leaves extra.lang alone.
  TtsGenerationOptions blank;
  ASSERT_FALSE(Resolve(Opts({{"lang", S("  ")}}), Opts({{"lang", S("en")}}), TtsModelKind::kVits,
                       TtsGenerationMode::kBatch, &blank)
                   .failed());
  EXPECT_EQ(blank.extra.at("lang"), "en");
}

// extra numbers and booleans become text (no throw); another type names `extra.<key>`.
TEST(TtsGenerationOptions, ExtraValuesAsText) {
  TtsGenerationOptions g;
  ASSERT_FALSE(Resolve({}, Opts({{"steps", N(5)}, {"temperature", N(0.65)}, {"big", N(1234567890)},
                                 {"neg", N(-2.5)}, {"zero", N(0)}, {"on", B(true)}, {"off", B(false)},
                                 {"text", S("a b")}}),
                       TtsModelKind::kVits, TtsGenerationMode::kBatch, &g)
                   .failed());
  EXPECT_EQ(g.extra.at("steps"), "5");
  EXPECT_EQ(g.extra.at("temperature"), "0.65");
  EXPECT_EQ(g.extra.at("big"), "1234567890");
  EXPECT_EQ(g.extra.at("neg"), "-2.5");
  EXPECT_EQ(g.extra.at("zero"), "0");
  EXPECT_EQ(g.extra.at("on"), "true");
  EXPECT_EQ(g.extra.at("off"), "false");
  EXPECT_EQ(g.extra.at("text"), "a b");
  EXPECT_EQ(sherpaonnx::TtsExtraNumberText(0.1), "0.1");
  EXPECT_EQ(sherpaonnx::TtsExtraNumberText(1.0 / 3.0), "0.3333333333333333");

  TtsGenerationError e = Resolve({}, Opts({{"bad", OptionValue::Unsupported()}}));
  ASSERT_TRUE(e.failed());
  EXPECT_EQ(e.code, "TTS_INVALID_ARGUMENT");
  EXPECT_NE(e.message.find("'extra.bad'"), std::string::npos) << e.message;
  e = Resolve({}, Opts({{"nan", N(kNaN)}}));
  ASSERT_TRUE(e.failed());
  EXPECT_NE(e.message.find("'extra.nan'"), std::string::npos) << e.message;
}

TEST(TtsGenerationOptions, ModelTypePolicy) {
  const OptionMap steps = Opts({{"numSteps", N(4)}});
  const OptionMap clone = Opts({{"referenceAudioBufferId", S("aud_off_1")}, {"referenceText", S("ref")}});
  OptionMap cloneSteps = clone;
  cloneSteps["numSteps"] = N(4);
  using K = TtsModelKind;
  using M = TtsGenerationMode;
  struct Row {
    const char* name;
    OptionMap options;
    K kind;
    M mode;
    const char* code;  // "" for ok
  };
  const Row rows[] = {
      {"numSteps on vits", steps, K::kVits, M::kBatch, "TTS_NUM_STEPS_UNSUPPORTED"},
      {"numSteps on kokoro live", steps, K::kKokoro, M::kLivePipeline, "TTS_NUM_STEPS_UNSUPPORTED"},
      {"numSteps on supertonic", steps, K::kSupertonic, M::kBatch, ""},
      {"numSteps on supertonic live", steps, K::kSupertonic, M::kLivePipeline, ""},
      {"numSteps on zipvoice without clone", steps, K::kZipvoice, M::kBatch, "TTS_NUM_STEPS_REQUIRES_VOICE_CLONE"},
      {"numSteps on pocket live without clone", steps, K::kPocket, M::kLivePipeline,
       "TTS_NUM_STEPS_REQUIRES_VOICE_CLONE"},
      {"numSteps on pocket with clone", cloneSteps, K::kPocket, M::kBatch, ""},
      {"clone on vits", clone, K::kVits, M::kBatch, "TTS_GENERATE_FAILED"},
      {"clone on zipvoice without reference text", Opts({{"referenceAudioBufferId", S("aud_off_1")}}), K::kZipvoice,
       M::kBatch, "TTS_GENERATE_FAILED"},
      {"clone on zipvoice", clone, K::kZipvoice, M::kBatch, ""},
      {"pocket without clone", {}, K::kPocket, M::kBatch, "TTS_GENERATE_FAILED"},
      {"pocket live without clone", {}, K::kPocket, M::kLivePipeline, ""},
      {"clone live on zipvoice", clone, K::kZipvoice, M::kLivePipeline, "TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED"},
      {"clone live on pocket", clone, K::kPocket, M::kLivePipeline, ""},
      {"plain vits", {}, K::kVits, M::kBatch, ""},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(row.name);
    const TtsGenerationError e = Resolve(row.options, {}, row.kind, row.mode);
    EXPECT_EQ(e.code, row.code) << e.message;
    if (std::string(row.code).empty()) EXPECT_FALSE(e.failed());
  }
}

TEST(TtsGenerationOptions, EngineCallOptions) {
  TtsGenerationOptions g;
  ASSERT_FALSE(Resolve(Opts({{"numSteps", N(6)}}), Opts({{"k", S("v")}}), TtsModelKind::kSupertonic,
                       TtsGenerationMode::kBatch, &g)
                   .failed());
  g.phonemeCodepoints = {{1, 2}, {3}};
  auto vo = sherpaonnx::MakeTtsVoiceCloneOptions(g, 0.2f);
  ASSERT_TRUE(vo.has_value());
  EXPECT_TRUE(vo->apply_num_steps);
  EXPECT_EQ(vo->num_steps, 6);
  EXPECT_EQ(vo->extra.at("k"), "v");
  EXPECT_EQ(vo->phoneme_codepoints.size(), 2u);
  EXPECT_FALSE(vo->apply_silence_scale);
  // Phonemes alone are not the plain path either.
  TtsGenerationOptions only;
  only.tokens = {{"a", "b"}};
  EXPECT_TRUE(sherpaonnx::MakeTtsVoiceCloneOptions(only, 0.2f).has_value());
}
