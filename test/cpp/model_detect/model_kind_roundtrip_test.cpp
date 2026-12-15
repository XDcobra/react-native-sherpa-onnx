/**
 * Host tests for the model-kind tables (sherpa-onnx-model-kinds.inc.h): for every enum, every row
 * round-trips (Parse(ToString(k)) == k), aliases parse to their kind, the one parse rule holds
 * (trim, ASCII case-insensitive; empty, "auto" and unknown text give kUnknown) and every kind
 * has a non-empty display name.
 */
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-online-stt.h"

#include <gtest/gtest.h>

#include <set>
#include <string>
#include <string_view>

namespace {

using namespace sherpaonnx;

template <typename E>
struct KindFns;

#define SO_TEST_KIND_TRAITS(Enum, Stem, TABLE)                                         \
  template <>                                                                          \
  struct KindFns<Enum> {                                                               \
    static const char* ToStr(Enum k) { return Enum##ToString(k); }                     \
    static const char* Display(Enum k) { return Enum##DisplayName(k); }                \
    static Enum Parse(std::string_view s) { return Parse##Stem##ModelType(s); }        \
    static constexpr const char* kName = #Enum;                                        \
  };

SO_TEST_KIND_TRAITS(SttModelKind, Stt, STT)
SO_TEST_KIND_TRAITS(OnlineSttModelKind, OnlineStt, ONLINE_STT)
SO_TEST_KIND_TRAITS(TtsModelKind, Tts, TTS)
SO_TEST_KIND_TRAITS(EnhancementModelKind, Enhancement, ENHANCEMENT)
SO_TEST_KIND_TRAITS(PunctuationModelKind, Punctuation, PUNCTUATION)
SO_TEST_KIND_TRAITS(VadModelKind, Vad, VAD)
SO_TEST_KIND_TRAITS(AlignmentModelKind, Alignment, ALIGNMENT)
SO_TEST_KIND_TRAITS(OcrModelKind, Ocr, OCR)
SO_TEST_KIND_TRAITS(SeparationModelKind, Separation, SEPARATION)
SO_TEST_KIND_TRAITS(SpeakerEmbeddingModelKind, SpeakerEmbedding, SPEAKER_EMBEDDING)
SO_TEST_KIND_TRAITS(DiarizationModelKind, Diarization, DIARIZATION)
SO_TEST_KIND_TRAITS(LanguageIdModelKind, LanguageId, LANGUAGE_ID)
SO_TEST_KIND_TRAITS(KwsModelKind, Kws, KWS)
SO_TEST_KIND_TRAITS(AudioTaggingModelKind, AudioTagging, AUDIO_TAGGING)

#define SO_TEST_ROW(E, e, str, disp)                                                   \
  {                                                                                    \
    using F = KindFns<E>;                                                              \
    EXPECT_STREQ(F::ToStr(E::e), str) << F::kName;                                     \
    EXPECT_EQ(F::Parse(F::ToStr(E::e)), E::e) << F::kName << " " << str;               \
    EXPECT_EQ(F::Parse(std::string("  ") + str + "\n"), E::e) << F::kName << " trim";  \
    std::string upper = str;                                                           \
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); \
    EXPECT_EQ(F::Parse(upper), E::e) << F::kName << " case " << upper;                 \
    EXPECT_GT(std::string(F::Display(E::e)).size(), 0u) << F::kName << " display";     \
    EXPECT_STRNE(F::Display(E::e), "Unknown") << F::kName << " display of " << str;    \
    EXPECT_TRUE(seen.insert(str).second) << F::kName << " duplicate canonical " << str; \
  }

#define SO_TEST_ALIAS(E, alias, e)                                                     \
  {                                                                                    \
    using F = KindFns<E>;                                                              \
    EXPECT_EQ(F::Parse(alias), E::e) << F::kName << " alias " << alias;                \
    EXPECT_EQ(F::Parse(std::string(" ") + alias + " "), E::e) << F::kName << " alias trim"; \
  }

#define SO_TEST_ENUM(Enum, Stem, TABLE)                                                \
  TEST(ModelKindTables, Enum##RowsAndAliases) {                                        \
    using F = KindFns<Enum>;                                                           \
    std::set<std::string> seen;                                                        \
    SO_##TABLE##_KINDS(SO_TEST_ROW, Enum)                                              \
    SO_##TABLE##_ALIASES(SO_TEST_ALIAS, Enum)                                          \
    EXPECT_STREQ(F::ToStr(Enum::kUnknown), "unknown");                                 \
    EXPECT_STREQ(F::Display(Enum::kUnknown), "Unknown");                               \
    EXPECT_EQ(F::Parse(""), Enum::kUnknown);                                           \
    EXPECT_EQ(F::Parse("   "), Enum::kUnknown);                                        \
    EXPECT_EQ(F::Parse("auto"), Enum::kUnknown);                                       \
    EXPECT_EQ(F::Parse("unknown"), Enum::kUnknown);                                    \
    EXPECT_EQ(F::Parse("not-a-model-type"), Enum::kUnknown);                           \
  }

SO_TEST_ENUM(SttModelKind, Stt, STT)
SO_TEST_ENUM(OnlineSttModelKind, OnlineStt, ONLINE_STT)
SO_TEST_ENUM(TtsModelKind, Tts, TTS)
SO_TEST_ENUM(EnhancementModelKind, Enhancement, ENHANCEMENT)
SO_TEST_ENUM(PunctuationModelKind, Punctuation, PUNCTUATION)
SO_TEST_ENUM(VadModelKind, Vad, VAD)
SO_TEST_ENUM(AlignmentModelKind, Alignment, ALIGNMENT)
SO_TEST_ENUM(OcrModelKind, Ocr, OCR)
SO_TEST_ENUM(SeparationModelKind, Separation, SEPARATION)
SO_TEST_ENUM(SpeakerEmbeddingModelKind, SpeakerEmbedding, SPEAKER_EMBEDDING)
SO_TEST_ENUM(DiarizationModelKind, Diarization, DIARIZATION)
SO_TEST_ENUM(LanguageIdModelKind, LanguageId, LANGUAGE_ID)
SO_TEST_ENUM(KwsModelKind, Kws, KWS)
SO_TEST_ENUM(AudioTaggingModelKind, AudioTagging, AUDIO_TAGGING)

}  // namespace

// The two latent bugs of the old per-platform copies.
TEST(ModelKindTables, ToneCtcHasAStringOnEveryPlatform) {
  EXPECT_STREQ(SttModelKindToString(SttModelKind::kToneCtc), "tone_ctc");
  EXPECT_EQ(ParseSttModelType("tone_ctc"), SttModelKind::kToneCtc);
  EXPECT_STREQ(OnlineSttModelKindToString(OnlineSttModelKind::kToneCtc), "tone_ctc");
}

TEST(ModelKindTables, ThreeDSpeakerAliasIsAcceptedEverywhere) {
  EXPECT_EQ(ParseSpeakerEmbeddingModelType("3dspeaker"),
            SpeakerEmbeddingModelKind::k3dSpeaker);
  EXPECT_EQ(ParseSpeakerEmbeddingModelType("3d-speaker"),
            SpeakerEmbeddingModelKind::k3dSpeaker);
  EXPECT_STREQ(SpeakerEmbeddingModelKindToString(SpeakerEmbeddingModelKind::k3dSpeaker),
               "3d-speaker");
}

TEST(ModelKindTables, OneParseRuleForPunctuationAndOcrToo) {
  EXPECT_EQ(ParsePunctuationModelType(" CT_Transformer "), PunctuationModelKind::kCtTransformer);
  EXPECT_EQ(ParsePunctuationModelType(" CNN_BiLSTM "), PunctuationModelKind::kCnnBilstm);
  // The engine (offline / online) is chosen by the API, not by a modelType alias.
  EXPECT_EQ(ParsePunctuationModelType("Online"), PunctuationModelKind::kUnknown);
  EXPECT_EQ(ParsePunctuationModelType("offline"), PunctuationModelKind::kUnknown);
  EXPECT_EQ(ParseOcrModelType("PaddleOCR"), OcrModelKind::kPpocr);
  EXPECT_EQ(ParseOcrModelType("PaddleOCR-VL"), OcrModelKind::kPaddleocrVl);
  // Case-insensitive input for the enums whose old copies were case-sensitive.
  EXPECT_EQ(ParseSttModelType("Sense_Voice"), SttModelKind::kSenseVoice);
  EXPECT_EQ(ParseVadModelType("TEN_VAD"), VadModelKind::kTenVad);
  EXPECT_EQ(ParseSttModelType("ctc"), SttModelKind::kZipformerCtc);
  EXPECT_EQ(ParseOnlineSttModelType("ctc"), OnlineSttModelKind::kZipformer2Ctc);
  EXPECT_EQ(ParseOnlineSttModelType("zipformer_ctc"), OnlineSttModelKind::kZipformer2Ctc);
}
