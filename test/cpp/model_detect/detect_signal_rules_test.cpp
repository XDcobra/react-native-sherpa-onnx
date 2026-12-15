/**
 * Host tests for the signals the detectors need before they claim a folder:
 *  - what an ASR-shaped tokens.txt is (and what it is not: melo, ARPAbet and pinyin tables),
 *  - a lexicon alone is no TTS signal when the tokens are ASR-shaped, and a foreign ONNX
 *    model_type rules VITS out,
 *  - a bare single .onnx is claimed by enhancement / speaker embedding only with a metadata signal,
 *  - hardware-specific names match whole tokens, never substrings,
 *  - the "auto" sentinel is read the same everywhere (trimmed, any case),
 *  - one directory-leaf helper.
 */
#include "fake_onnx_model.h"
#include "common/ModelFileResolve.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-model-detect.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using fake_onnx::FakeOnnxModel;
using fake_onnx::TempDir;
using fake_onnx::WriteFile;
using sherpaonnx::model_detect::TokensLookLikeAsrVocabulary;

using Props = std::vector<std::pair<std::string, std::string>>;

const char* kAsrTokens = "<blk> 0\n<sos/eos> 1\n<unk> 2\nhello 3\nworld 4\n";
const char* kTtsTokens = "_ 0\n^ 1\n$ 2\na 3\nb 4\n";

fs::path TokensFile(const std::string& name, const std::string& text) {
  const fs::path dir = TempDir("signal_tokens_" + name);
  WriteFile(dir / "tokens.txt", text);
  return dir / "tokens.txt";
}

bool AsrShaped(const std::string& name, const std::string& text) {
  const fs::path p = TokensFile(name, text);
  const bool r = TokensLookLikeAsrVocabulary(p.string());
  fs::remove_all(p.parent_path());
  return r;
}

// A pack folder `name` under its own temp root; `props` null writes a model without metadata.
fs::path MakePack(const std::string& name, const std::string& modelFile, const Props* props,
                  const std::string& tokens) {
  const fs::path dir = TempDir("signal_" + name) / name;
  fs::create_directories(dir);
  WriteFile(dir / modelFile, props ? FakeOnnxModel(*props) : std::string(4096, 'x'));
  if (!tokens.empty()) WriteFile(dir / "tokens.txt", tokens);
  return dir;
}

void Cleanup(const fs::path& dir) { fs::remove_all(dir.parent_path()); }

}  // namespace

// ---- tokens.txt shape -------------------------------------------------------------------------

TEST(TokensShape, MeloSymbolTableIsNotAsr) {
  // melo-vits: punctuation and the phone set, no ASR specials.
  EXPECT_FALSE(AsrShaped("melo", "_ 0\n\" 1\n( 2\n\xE2\x80\xA6 3\naa 4\nae 5\nah 6\nai 7\nan 8\nang 9\nao 10\nb 11\n"));
}

TEST(TokensShape, ArpabetTableIsNotAsr) {
  EXPECT_FALSE(AsrShaped("arpabet",
                         "AA 0\nAA0 1\nAA1 2\nAA2 3\nAE 4\nAE0 5\nAE1 6\nAE2 7\nAH 8\nAH0 9\nAH1 10\n"
                         "AH2 11\nAO 12\nAO0 13\nAO1 14\nAO2 15\nB 16\nCH 17\nD 18\n"));
}

TEST(TokensShape, PinyinTableIsNotAsr) {
  EXPECT_FALSE(AsrShaped("pinyin",
                         "a 0\nai 1\nan 2\nang 3\nao 4\nba 5\nbai 6\nban 7\nbang 8\nbao 9\nbei 10\n"
                         "ben 11\nbeng 12\nbi 13\nbian 14\nbiao 15\nbie 16\n"));
}

TEST(TokensShape, EightBase64LookingPhoneLinesAreNotAnAsrShape) {
  // The Whisper-shape rule (eight base64-looking lines) is gone: it matched phone tables.
  std::string t;
  for (const char* p : {"aa", "ae", "ah", "ao", "aw", "ay", "eh", "er", "ey", "ih", "iy"}) {
    t += std::string(p) + " " + std::to_string(t.size()) + "\n";
  }
  EXPECT_FALSE(AsrShaped("phones", t));
}

TEST(TokensShape, AsrSpecialsAndWhisperProbeAreAsr) {
  EXPECT_TRUE(AsrShaped("asr", kAsrTokens));
  EXPECT_TRUE(AsrShaped("whisper", "IQ== 0\nIg== 1\nIw== 2\n"));
  EXPECT_TRUE(AsrShaped("sos", "<sos> 0\nhello 1\n"));
}

TEST(TokensShape, Utf8ByteOrderMarkIsIgnored) {
  const std::string bom = "\xEF\xBB\xBF";
  EXPECT_TRUE(AsrShaped("bom-asr", bom + "<blk> 0\nhello 1\n"));
  EXPECT_TRUE(AsrShaped("bom-whisper", bom + "IQ== 0\nIg== 1\n"));
  // The BOM must not hide the piper table start ("_" "^" "$") behind a bogus first token.
  EXPECT_FALSE(AsrShaped("bom-piper", bom + "_ 0\n^ 1\n$ 2\n<unk> 3\n"));
}

TEST(TokensShape, UserExportWithMeloTokensStaysVits) {
  const fs::path dir = MakePack("my-melo-export", "model.onnx", nullptr,
                                "_ 0\n\" 1\n( 2\naa 3\nae 4\nah 5\n");
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

// ---- TTS signals ------------------------------------------------------------------------------

TEST(TtsSignals, LexiconAloneDoesNotMakeAsrShapedTokensVits) {
  // streaming-zipformer-ctc-small-2024-03-18: an HLG lexicon next to ASR tokens.
  const fs::path dir = MakePack("streaming-zipformer-ctc-small-2024-03-18",
                                "ctc-epoch-30-avg-3-chunk-16-left-128.onnx", nullptr, kAsrTokens);
  WriteFile(dir / "lexicon.txt", "hello h e l o\n");
  WriteFile(dir / "HLG.fst", "x");
  const auto tts = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_NE(tts.selectedKind, sherpaonnx::TtsModelKind::kVits);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts") << r.modelType;
  EXPECT_EQ(r.category, "stt") << r.error;
  Cleanup(dir);
}

TEST(TtsSignals, LexiconStaysASignalForTtsShapedTokens) {
  const fs::path dir = MakePack("my-voice-export", "model.onnx", nullptr, kTtsTokens);
  WriteFile(dir / "lexicon.txt", "hello h e l o\n");
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_EQ(r.category, "tts");
  EXPECT_EQ(r.modelType, "vits");
  Cleanup(dir);
}

TEST(TtsSignals, ForeignOnnxModelTypeRulesVitsOut) {
  const Props props = {{"model_type", "zipformer2"}};
  const fs::path dir = MakePack("my-export", "model.onnx", &props, kTtsTokens);
  WriteFile(dir / "lexicon.txt", "hello h e l o\n");
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_NE(r.selectedKind, sherpaonnx::TtsModelKind::kVits);
  Cleanup(dir);
}

TEST(TtsSignals, VitsModelTypeStaysAClaimWithAsrLookingTokens) {
  const Props props = {{"model_type", " VITS "}};
  const fs::path dir = MakePack("my-export", "model.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

// ---- enhancement / speaker generic fallback ---------------------------------------------------

TEST(GenericFallback, TdnnYesnoIsNotEnhancement) {
  const fs::path dir = MakePack("sherpa-onnx-tdnn-yesno", "model-epoch-14-avg-2.onnx", nullptr,
                                "<blk> 0\nNO 1\nYES 2\n");
  WriteFile(dir / "HLG.fst", "x");
  const auto enh = sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_FALSE(enh.ok);
  EXPECT_EQ(enh.selectedKind, sherpaonnx::EnhancementModelKind::kUnknown);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "enhancement") << r.modelType;
  // The next generic single-file claimant, alignment, needs a wav2vec2 signal too.
  EXPECT_NE(r.category, "alignment") << r.modelType;
  EXPECT_EQ(sherpaonnx::DetectAlignmentModel(dir.string(), "auto", "").selectedKind,
            sherpaonnx::AlignmentModelKind::kUnknown);
  Cleanup(dir);
}

TEST(GenericFallback, AlignmentNeedsAWav2vec2Signal) {
  fs::path dir = MakePack("my-aligner", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectAlignmentModel(dir.string(), "auto", "").selectedKind,
            sherpaonnx::AlignmentModelKind::kUnknown);
  Cleanup(dir);
  dir = MakePack("my-aligner", "model.onnx", nullptr, "");
  WriteFile(dir / "vocab.json", "{}");
  EXPECT_EQ(sherpaonnx::DetectAlignmentModel(dir.string(), "auto", "").selectedKind,
            sherpaonnx::AlignmentModelKind::kWav2Vec2);
  Cleanup(dir);
  dir = MakePack("wav2vec2-base-960h", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectAlignmentModel(dir.string(), "auto", "").selectedKind,
            sherpaonnx::AlignmentModelKind::kWav2Vec2);
  Cleanup(dir);
  dir = MakePack("my-aligner", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectAlignmentModel(dir.string(), "wav2vec2", "").selectedKind,
            sherpaonnx::AlignmentModelKind::kWav2Vec2);
  Cleanup(dir);
}

TEST(GenericFallback, BareModelOnnxWithoutSignalIsNotEnhancementOrSpeaker) {
  const fs::path dir = MakePack("some-pack", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "").selectedKind,
            sherpaonnx::EnhancementModelKind::kUnknown);
  EXPECT_EQ(sherpaonnx::DetectSpeakerEmbeddingModel(dir.string(), std::nullopt, "auto", "").selectedKind,
            sherpaonnx::SpeakerEmbeddingModelKind::kUnknown);
  Cleanup(dir);
}

TEST(GenericFallback, EnhancementMetadataModelTypeIsTheSignal) {
  const Props gtcrn = {{"model_type", "gtcrn"}};
  fs::path dir = MakePack("my-denoiser", "model.onnx", &gtcrn, "");
  auto r = sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::EnhancementModelKind::kGtcrn) << r.error;
  Cleanup(dir);
  const Props dpdf = {{"model_type", "DPDFNet"}};
  dir = MakePack("my-denoiser", "model.onnx", &dpdf, "");
  r = sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::EnhancementModelKind::kDpdfNet) << r.error;
  Cleanup(dir);
  // A voxlock or foreign value is no claim for a single file.
  const Props other = {{"model_type", "voxlock"}};
  dir = MakePack("my-denoiser", "model.onnx", &other, "");
  EXPECT_EQ(sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "").selectedKind,
            sherpaonnx::EnhancementModelKind::kUnknown);
  Cleanup(dir);
}

TEST(GenericFallback, EnhancementNameAndExplicitTypeStillWork) {
  fs::path dir = MakePack("gtcrn-simple", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "auto", "").selectedKind,
            sherpaonnx::EnhancementModelKind::kGtcrn);
  Cleanup(dir);
  dir = MakePack("my-denoiser", "model.onnx", nullptr, "");
  EXPECT_EQ(sherpaonnx::DetectEnhancementModel(dir.string(), std::nullopt, "gtcrn", "").selectedKind,
            sherpaonnx::EnhancementModelKind::kGtcrn);
  Cleanup(dir);
}

TEST(GenericFallback, SpeakerFrameworkMetadataIsTheSignal) {
  const Props wespeaker = {{"framework", "wespeaker"}};
  fs::path dir = MakePack("my-speaker-model", "model.onnx", &wespeaker, "");
  auto r = sherpaonnx::DetectSpeakerEmbeddingModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker) << r.error;
  Cleanup(dir);
  const Props threeD = {{"framework", "3d-speaker"}};
  dir = MakePack("my-speaker-model", "model.onnx", &threeD, "");
  r = sherpaonnx::DetectSpeakerEmbeddingModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker) << r.error;
  Cleanup(dir);
  const Props foreign = {{"framework", "sherpa"}};
  dir = MakePack("my-speaker-model", "model.onnx", &foreign, "");
  EXPECT_EQ(sherpaonnx::DetectSpeakerEmbeddingModel(dir.string(), std::nullopt, "auto", "").selectedKind,
            sherpaonnx::SpeakerEmbeddingModelKind::kUnknown);
  Cleanup(dir);
}

// ---- hardware-specific names ------------------------------------------------------------------

namespace {
using sherpaonnx::model_detect::FileEntry;
std::vector<FileEntry> Files(const std::string& dir, const std::vector<std::string>& names) {
  std::vector<FileEntry> out;
  for (const auto& n : names) {
    std::string lower = n;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    out.push_back({dir + "/" + n, n, lower, 1000});
  }
  return out;
}
}  // namespace

TEST(HardwareNames, SubstringsOfLongerWordsAreNotHardwareSpecific) {
  const std::string dir = "/models/zipformer-en";
  const auto r = sherpaonnx::DetectSttModelFromFileList(
      Files(dir, {"encoder-cannibal.onnx", "decoder-cannon.onnx", "joiner-rknnish.onnx", "tokens.txt"}), dir,
      "transducer");
  EXPECT_FALSE(r.isHardwareSpecificUnsupported);
}

TEST(HardwareNames, WholeTokensAndExtensionsAreHardwareSpecific) {
  const std::string dir = "/models/zipformer-en";
  auto flagged = [&](const std::vector<std::string>& names) {
    return sherpaonnx::DetectSttModelFromFileList(Files(dir, names), dir, "transducer")
        .isHardwareSpecificUnsupported;
  };
  EXPECT_TRUE(flagged({"encoder.rknn", "tokens.txt"}));
  EXPECT_TRUE(flagged({"encoder.om", "tokens.txt"}));
  EXPECT_TRUE(flagged({"encoder-rk3588-fp16.onnx", "tokens.txt"}));
  EXPECT_TRUE(flagged({"encoder.cann.onnx", "tokens.txt"}));
  EXPECT_TRUE(flagged({"encoder_910b.onnx", "tokens.txt"}));
  const std::string hwDir = "/models/sherpa-onnx-rk3588-zipformer";
  EXPECT_TRUE(sherpaonnx::DetectSttModelFromFileList(Files(hwDir, {"tokens.txt"}), hwDir, "transducer")
                  .isHardwareSpecificUnsupported);
}

TEST(DetectionSources, FirstOccurrenceKeepsItsPosition) {
  using Source = sherpaonnx::DetectionSource;
  std::vector<Source> sources;
  for (auto source : {Source::kDirName, Source::kFileListing, Source::kDirName}) {
    AppendUniqueDetectionSource(sources, source);
  }
  EXPECT_EQ(sources, (std::vector<Source>{Source::kDirName, Source::kFileListing}));
}

TEST(ModelFileResolve, ConventionalThenFamilyThenLexical) {
  using sherpaonnx::ResolveModelFileInDir;
  const auto dir = TempDir("resolve_model");
  EXPECT_EQ(ResolveModelFileInDir(dir.string()), dir.string());
  WriteFile(dir / "segmentation.onnx", "");
  WriteFile(dir / "another.ort", "");
  EXPECT_EQ(ResolveModelFileInDir(dir.string()), (dir / "another.ort").string());
  EXPECT_EQ(ResolveModelFileInDir(dir.string(), {"segmentation.onnx"}), (dir / "segmentation.onnx").string());
  WriteFile(dir / "model.int8.ort", "");
  EXPECT_EQ(ResolveModelFileInDir(dir.string(), {"segmentation.onnx"}), (dir / "model.int8.ort").string());
  EXPECT_EQ(ResolveModelFileInDir((dir / "another.ort").string()), (dir / "another.ort").string());
  fs::remove_all(dir);
}

// ---- the "auto" sentinel ----------------------------------------------------------------------

TEST(AutoSentinel, OneReadingForEveryCaseAndSpacing) {
  using sherpaonnx::model_kinds::AutoOrModelType;
  using sherpaonnx::model_kinds::IsAutoModelType;
  for (const char* s : {"", " ", "auto", "AUTO", "Auto", " auto ", "\tAuTo\n"}) {
    EXPECT_TRUE(IsAutoModelType(s)) << "'" << s << "'";
    EXPECT_EQ(AutoOrModelType(s), "auto");
  }
  for (const char* s : {"whisper", "autox", "auto detect", "silero_vad"}) {
    EXPECT_FALSE(IsAutoModelType(s)) << s;
    EXPECT_EQ(AutoOrModelType(s), s);
  }
}

TEST(AutoSentinel, DetectFunctionsTreatSpelledSentinelAsAuto) {
  const std::string dir = "/models/zipformer-en";
  const auto stt = sherpaonnx::DetectSttModelFromFileList(
      Files(dir, {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt"}), dir, " AUTO ");
  EXPECT_EQ(stt.selectedKind, sherpaonnx::SttModelKind::kTransducer) << stt.error;

  fs::path pack = MakePack("my-voice-export", "model.onnx", nullptr, kTtsTokens);
  const auto tts = sherpaonnx::DetectTtsModel(pack.string(), std::nullopt, "Auto ", "");
  EXPECT_EQ(tts.selectedKind, sherpaonnx::TtsModelKind::kVits) << tts.error;
  Cleanup(pack);

  const auto vad = sherpaonnx::DetectVadModelFromFileList(
      Files("/models/silero-vad", {"silero_vad.onnx"}), "/models/silero-vad", "AUTO");
  EXPECT_EQ(vad.selectedKind, sherpaonnx::VadModelKind::kSileroVad) << vad.error;
}

// ---- one directory-leaf helper ----------------------------------------------------------------

TEST(DirLeaf, TrailingSeparatorsAreIgnored) {
  using sherpaonnx::model_detect::DirLeafName;
  EXPECT_EQ(DirLeafName("/a/b/vits-piper"), "vits-piper");
  EXPECT_EQ(DirLeafName("/a/b/vits-piper/"), "vits-piper");
  EXPECT_EQ(DirLeafName("/a/b/vits-piper//"), "vits-piper");
  EXPECT_EQ(DirLeafName("C:\\a\\gtcrn-simple\\"), "gtcrn-simple");
  EXPECT_EQ(DirLeafName("leaf"), "leaf");
}

TEST(DirLeaf, NameHintOfTrailingSlashFolderComesFromTheLeaf) {
  // A trailing slash used to give an empty leaf and so no name hint.
  fs::path dir = MakePack("gtcrn-simple", "model.onnx", nullptr, "");
  const auto r = sherpaonnx::DetectEnhancementModel(dir.string() + "/", std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::EnhancementModelKind::kGtcrn) << r.error;
  Cleanup(dir);
}
