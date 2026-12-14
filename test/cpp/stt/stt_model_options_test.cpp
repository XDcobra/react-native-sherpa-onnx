#include <gtest/gtest.h>

#include <limits>

#include "sherpa-onnx-stt-model-options.h"

namespace {

using sherpaonnx::OptionMap;
using sherpaonnx::OptionValue;
using sherpaonnx::ParsedSttModelOptions;
using sherpaonnx::ParseSttModelOptions;
using sherpaonnx::SttModelOptionBlocks;

bool Parse(const SttModelOptionBlocks& b, ParsedSttModelOptions* out, std::string* err = nullptr) {
  std::string e;
  const bool ok = ParseSttModelOptions(b, out, err ? err : &e);
  return ok;
}

TEST(SttModelOptions, EmptyAndAbsentBlocksAreTheSame) {
  SttModelOptionBlocks b;  // every block absent
  ParsedSttModelOptions a;
  ASSERT_TRUE(Parse(b, &a));
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.whisper), nullptr);
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.senseVoice), nullptr);
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.canary), nullptr);
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.funasrNano), nullptr);
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.qwen3Asr), nullptr);
  EXPECT_EQ(sherpaonnx::SttOptionsPtr(a.cohereTranscribe), nullptr);
  // `{}` is an empty map: the same result.
  b.funasrNano = OptionMap{};
  b.whisper = OptionMap{};
  ParsedSttModelOptions e;
  ASSERT_TRUE(Parse(b, &e));
  EXPECT_FALSE(e.funasrNano.has_value());
  EXPECT_FALSE(e.whisper.has_value());
}

TEST(SttModelOptions, LargeSeedKeepsItsValue) {
  SttModelOptionBlocks b;
  b.funasrNano["seed"] = OptionValue::Number(123456789);
  b.qwen3Asr["seed"] = OptionValue::Number(123456789);
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  ASSERT_TRUE(p.funasrNano.has_value());
  ASSERT_TRUE(p.funasrNano->seed.has_value());
  EXPECT_EQ(*p.funasrNano->seed, 123456789);
  EXPECT_EQ(*p.qwen3Asr->seed, 123456789);
  // The value a Double.toString of 1.2345678E7 used to lose (std::stoi gave 1).
  b.funasrNano["seed"] = OptionValue::Number(1.2345678e7);
  ASSERT_TRUE(Parse(b, &p));
  EXPECT_EQ(*p.funasrNano->seed, 12345678);
}

TEST(SttModelOptions, LargeWholeNumbersOfQwen3) {
  SttModelOptionBlocks b;
  b.qwen3Asr["maxNewTokens"] = OptionValue::Number(12345678);
  b.qwen3Asr["maxTotalLen"] = OptionValue::Number(2.0e7);
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  EXPECT_EQ(*p.qwen3Asr->max_new_tokens, 12345678);
  EXPECT_EQ(*p.qwen3Asr->max_total_len, 20000000);
  EXPECT_FALSE(p.qwen3Asr->seed.has_value());
  EXPECT_FALSE(p.qwen3Asr->temperature.has_value());
}

TEST(SttModelOptions, WhisperStringsAndBools) {
  SttModelOptionBlocks b;
  b.whisper["language"] = OptionValue::String("de");
  b.whisper["task"] = OptionValue::String("translate");
  b.whisper["tailPaddings"] = OptionValue::Number(12345678);
  b.whisper["enableTokenTimestamps"] = OptionValue::Bool(true);
  b.whisper["enableSegmentTimestamps"] = OptionValue::Bool(false);
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  const auto& w = *p.whisper;
  EXPECT_EQ(*w.language, "de");
  EXPECT_EQ(*w.task, "translate");
  EXPECT_EQ(*w.tail_paddings, 12345678);
  EXPECT_EQ(w.enable_token_timestamps, std::optional<bool>(true));
  EXPECT_EQ(w.enable_segment_timestamps, std::optional<bool>(false));
}

TEST(SttModelOptions, EveryBlockKeyIsRead) {
  SttModelOptionBlocks b;
  b.senseVoice["language"] = OptionValue::String("en");
  b.senseVoice["enableItn"] = OptionValue::Bool(true);
  b.canary["srcLang"] = OptionValue::String("en");
  b.canary["tgtLang"] = OptionValue::String("de");
  b.canary["enablePunctuation"] = OptionValue::Bool(false);
  b.funasrNano["systemPrompt"] = OptionValue::String("s");
  b.funasrNano["userPrompt"] = OptionValue::String("u");
  b.funasrNano["maxNewTokens"] = OptionValue::Number(64);
  b.funasrNano["temperature"] = OptionValue::Number(0.5);
  b.funasrNano["topP"] = OptionValue::Number(0.25);
  b.funasrNano["language"] = OptionValue::String("zh");
  b.funasrNano["enableItn"] = OptionValue::Bool(true);
  b.funasrNano["hotwords"] = OptionValue::String("a,b");
  b.cohereTranscribe["language"] = OptionValue::String("fr");
  b.cohereTranscribe["enablePunctuation"] = OptionValue::Bool(true);
  b.cohereTranscribe["enableItn"] = OptionValue::Bool(false);
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  EXPECT_EQ(*p.senseVoice->language, "en");
  EXPECT_EQ(p.senseVoice->use_itn, std::optional<bool>(true));
  EXPECT_EQ(*p.canary->src_lang, "en");
  EXPECT_EQ(*p.canary->tgt_lang, "de");
  EXPECT_EQ(p.canary->use_pnc, std::optional<bool>(false));
  EXPECT_EQ(*p.funasrNano->system_prompt, "s");
  EXPECT_EQ(*p.funasrNano->user_prompt, "u");
  EXPECT_EQ(*p.funasrNano->max_new_tokens, 64);
  EXPECT_FLOAT_EQ(*p.funasrNano->temperature, 0.5f);
  EXPECT_FLOAT_EQ(*p.funasrNano->top_p, 0.25f);
  EXPECT_EQ(*p.funasrNano->language, "zh");
  EXPECT_EQ(p.funasrNano->itn, std::optional<bool>(true));
  EXPECT_EQ(*p.funasrNano->hotwords, "a,b");
  EXPECT_EQ(*p.cohereTranscribe->language, "fr");
  EXPECT_EQ(p.cohereTranscribe->use_punct, std::optional<bool>(true));
  EXPECT_EQ(p.cohereTranscribe->use_itn, std::optional<bool>(false));
}

TEST(SttModelOptions, Qwen3HotwordsStayRawForTheEngineNormaliser) {
  SttModelOptionBlocks b;
  b.qwen3Asr["hotwords"] = OptionValue::String("  alpha ,\nbeta\r\n gamma ");
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  EXPECT_EQ(*p.qwen3Asr->hotwords, "  alpha ,\nbeta\r\n gamma ");
}

TEST(SttModelOptions, WrongTypeNamesBlockAndKey) {
  SttModelOptionBlocks b;
  b.funasrNano["seed"] = OptionValue::String("123456789");
  ParsedSttModelOptions p;
  std::string err;
  EXPECT_FALSE(Parse(b, &p, &err));
  EXPECT_NE(err.find("modelOptions.funasrNano"), std::string::npos) << err;
  EXPECT_NE(err.find("seed"), std::string::npos) << err;
  EXPECT_NE(err.find("number"), std::string::npos) << err;

  SttModelOptionBlocks c;
  c.whisper["enableTokenTimestamps"] = OptionValue::Number(1);
  EXPECT_FALSE(Parse(c, &p, &err));
  EXPECT_NE(err.find("enableTokenTimestamps"), std::string::npos) << err;
  EXPECT_NE(err.find("boolean"), std::string::npos) << err;
}

TEST(SttModelOptions, OutOfRangeAndNonFiniteNumbersAreErrors) {
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (double bad : {3e9, -3e9, inf, nan}) {
    SttModelOptionBlocks b;
    b.qwen3Asr["seed"] = OptionValue::Number(bad);
    ParsedSttModelOptions p;
    std::string err;
    EXPECT_FALSE(Parse(b, &p, &err)) << bad;
    EXPECT_NE(err.find("seed"), std::string::npos) << err;
  }
  SttModelOptionBlocks f;
  f.funasrNano["temperature"] = OptionValue::Number(nan);
  ParsedSttModelOptions p;
  std::string err;
  EXPECT_FALSE(Parse(f, &p, &err));
  EXPECT_NE(err.find("temperature"), std::string::npos) << err;
}

TEST(SttModelOptions, AFailedParseLeavesTheOutputUntouched) {
  SttModelOptionBlocks ok;
  ok.whisper["language"] = OptionValue::String("en");
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(ok, &p));
  SttModelOptionBlocks bad;
  bad.whisper["language"] = OptionValue::Number(1);
  EXPECT_FALSE(Parse(bad, &p));
  ASSERT_TRUE(p.whisper.has_value());
  EXPECT_EQ(*p.whisper->language, "en");
}

TEST(SttModelOptions, UnknownKeysAreIgnored) {
  SttModelOptionBlocks b;
  b.whisper["notAnOption"] = OptionValue::Number(1);
  ParsedSttModelOptions p;
  ASSERT_TRUE(Parse(b, &p));
  ASSERT_TRUE(p.whisper.has_value());  // a non-empty block: present, nothing set
  EXPECT_FALSE(p.whisper->language.has_value());
}

TEST(SttModelOptions, FractionalIntegerOptionsAreRejectedNotRounded) {
  for (double bad : {1.5, 0.4, 123456789.5, -2.5}) {
    SttModelOptionBlocks b;
    b.funasrNano["seed"] = OptionValue::Number(bad);
    ParsedSttModelOptions p;
    std::string err;
    EXPECT_FALSE(Parse(b, &p, &err)) << bad;
    EXPECT_NE(err.find("modelOptions.funasrNano"), std::string::npos) << err;
    EXPECT_NE(err.find("seed"), std::string::npos) << err;
    EXPECT_NE(err.find("must be a whole number"), std::string::npos) << err;
  }
  SttModelOptionBlocks w;
  w.whisper["tailPaddings"] = OptionValue::Number(1.5);
  ParsedSttModelOptions p;
  std::string err;
  EXPECT_FALSE(Parse(w, &p, &err));
  EXPECT_NE(err.find("modelOptions.whisper"), std::string::npos) << err;
  EXPECT_NE(err.find("tailPaddings"), std::string::npos) << err;
  // Floats keep their fractions.
  SttModelOptionBlocks f;
  f.qwen3Asr["temperature"] = OptionValue::Number(0.75);
  ASSERT_TRUE(Parse(f, &p, &err)) << err;
  EXPECT_FLOAT_EQ(*p.qwen3Asr->temperature, 0.75f);
}

TEST(SttModelOptions, FloatsBeyondTheFloatRangeAreRejected) {
  for (double bad : {1e39, -1e39}) {
    SttModelOptionBlocks b;
    b.funasrNano["topP"] = OptionValue::Number(bad);
    ParsedSttModelOptions p;
    std::string err;
    EXPECT_FALSE(Parse(b, &p, &err)) << bad;
    EXPECT_NE(err.find("topP"), std::string::npos) << err;
  }
}

TEST(SttModelOptions, UnsupportedEntriesAreRejectedLikeIos) {
  SttModelOptionBlocks b;
  b.cohereTranscribe["language"] = OptionValue::Unsupported();
  ParsedSttModelOptions p;
  std::string err;
  EXPECT_FALSE(Parse(b, &p, &err));
  EXPECT_EQ(err, "modelOptions.cohereTranscribe: option 'language' has an unsupported value type");
  // A key the parser does not read is rejected too (the bridge could not type it).
  SttModelOptionBlocks c;
  c.whisper["somethingElse"] = OptionValue::Unsupported();
  EXPECT_FALSE(Parse(c, &p, &err));
  EXPECT_NE(err.find("somethingElse"), std::string::npos) << err;
}

TEST(SttModelOptions, Qwen3HotwordsNormaliserTrimsUnicodeSpacesAndSplitsFullWidthComma) {
  using sherpaonnx::NormalizeQwen3HotwordsCsv;
  EXPECT_EQ(NormalizeQwen3HotwordsCsv("  alpha ,\nbeta\r\n gamma "), "alpha,beta,gamma");
  EXPECT_EQ(NormalizeQwen3HotwordsCsv(""), "");
  EXPECT_EQ(NormalizeQwen3HotwordsCsv(" , ,\n"), "");
  // U+3000 ideographic space and U+00A0 no-break space around a hotword.
  EXPECT_EQ(NormalizeQwen3HotwordsCsv("\xE3\x80\x80" "alpha" "\xE3\x80\x80,\xC2\xA0" "beta\xC2\xA0"),
            "alpha,beta");
  // Other Unicode spaces: U+2003 em space, U+202F narrow no-break space, U+205F.
  EXPECT_EQ(NormalizeQwen3HotwordsCsv("\xE2\x80\x83x\xE2\x80\xAF,\xE2\x81\x9Fy"), "x,y");
  // The full-width comma U+FF0C separates like ','.
  EXPECT_EQ(NormalizeQwen3HotwordsCsv("\xE6\xB7\xB1\xE5\xBA\xA6\xEF\xBC\x8C" "\xE5\xAD\xA6\xE4\xB9\xA0"),
            "\xE6\xB7\xB1\xE5\xBA\xA6,\xE5\xAD\xA6\xE4\xB9\xA0");
  // Inner spaces and multi-byte characters that share lead bytes with spaces stay.
  EXPECT_EQ(NormalizeQwen3HotwordsCsv(" two words "), "two words");
  EXPECT_EQ(NormalizeQwen3HotwordsCsv("\xE3\x81\x82,\xE3\x80\x82"), "\xE3\x81\x82,\xE3\x80\x82");
}

}  // namespace
