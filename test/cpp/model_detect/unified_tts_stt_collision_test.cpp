/**
 * Host tests for the unified detector on single-file STT packs.
 *
 * The unified order tries TTS first. A folder with one `model.onnx` and a `tokens.txt` fits
 * the VITS layout, so an ASR pack (SenseVoice, NeMo CTC, Paraformer, Zipformer CTC) must not
 * be claimed as TTS unless something says the pack is a TTS model: ONNX `model_type`
 * (vits / melo-vits), a lexicon, an espeak-ng-data folder, or a folder name with "vits".
 * User exports without any such signal are decided by the shape of `tokens.txt`.
 */
#include "fake_onnx_model.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-model-detect.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using fake_onnx::FakeOnnxModel;
using fake_onnx::TempDir;
using fake_onnx::WriteFile;

const char* kAsrTokens = "<blk> 0\n<sos/eos> 1\n<unk> 2\nhello 3\nworld 4\n";
const char* kTtsTokens = "_ 0\n^ 1\n$ 2\na 3\nb 4\n";

fs::path MakePack(const std::string& name, const std::string& modelFile,
                  const std::vector<std::pair<std::string, std::string>>* props,
                  const std::string& tokens) {
  const fs::path dir = TempDir("collision_" + name) / name;
  fs::create_directories(dir);
  WriteFile(dir / modelFile,
            props ? FakeOnnxModel(*props) : std::string(4096, 'x'));
  WriteFile(dir / "tokens.txt", tokens);
  return dir;
}

void Cleanup(const fs::path& dir) { fs::remove_all(dir.parent_path()); }

}  // namespace

TEST(UnifiedTtsSttCollision, SenseVoicePackIsStt) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "sense_voice_ctc"}};
  const fs::path dir = MakePack("sense-voice-pack", "model.int8.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts") << r.modelType;
  EXPECT_EQ(r.category, "stt");
  EXPECT_EQ(r.modelType, "sense_voice");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, NemoCtcPackIsNotTts) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "EncDecCTCModel"}};
  const fs::path dir = MakePack("nemo-ctc-pack", "model.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts") << r.modelType;
  EXPECT_EQ(r.category, "stt");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, ParaformerPackIsNotTts) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "paraformer"}};
  const fs::path dir = MakePack("paraformer-pack", "model.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts") << r.modelType;
  EXPECT_EQ(r.category, "stt");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, ZipformerCtcPackIsNotTts) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "zipformer2_ctc"}};
  const fs::path dir = MakePack("zipformer-ctc-pack", "model.int8.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts") << r.modelType;
  EXPECT_EQ(r.category, "stt");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, FeatureTtsDetectDoesNotClaimAsrShapedFolders) {
  struct Case {
    const char* name;
    const char* modelType;
  } cases[] = {{"sense-voice-pack", "sense_voice_ctc"},
               {"nemo-ctc-pack", "EncDecCTCModel"},
               {"paraformer-pack", "paraformer"},
               {"zipformer-ctc-pack", "zipformer2_ctc"}};
  for (const auto& c : cases) {
    const std::vector<std::pair<std::string, std::string>> props = {{"model_type", c.modelType}};
    const fs::path dir = MakePack(c.name, "model.onnx", &props, kAsrTokens);
    const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
    EXPECT_NE(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << c.name;
    EXPECT_FALSE(r.ok) << c.name;
    Cleanup(dir);
  }
}

TEST(UnifiedTtsSttCollision, VitsMetadataPackStaysTts) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "vits"}};
  const fs::path dir = MakePack("vits-piper-en-test", "model.onnx", &props, kTtsTokens);
  fs::create_directories(dir / "espeak-ng-data");
  WriteFile(dir / "espeak-ng-data" / "phontab", "x");
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_EQ(r.category, "tts");
  EXPECT_EQ(r.modelType, "vits");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, MeloVitsMetadataAloneIsEnough) {
  const std::vector<std::pair<std::string, std::string>> props = {{"model_type", "Melo-VITS"}};
  // Tokens that look like an ASR vocabulary must not override an explicit TTS model_type.
  const fs::path dir = MakePack("my-melo-export", "model.onnx", &props, kAsrTokens);
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, UserExportWithLexiconStaysTts) {
  const fs::path dir = MakePack("my-voice-export", "model.onnx", nullptr, kTtsTokens);
  WriteFile(dir / "lexicon.txt", "hello h e l o\n");
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_EQ(r.category, "tts");
  EXPECT_EQ(r.modelType, "vits");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, UserExportWithEspeakDataStaysTts) {
  const fs::path dir = MakePack("my-voice-export", "model.onnx", nullptr, kAsrTokens);
  WriteFile(dir / "espeak-ng-data" / "phontab", "x");
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, UserExportWithoutSignalAndTtsTokensKeepsVits) {
  const fs::path dir = MakePack("my-voice-export", "model.onnx", nullptr, kTtsTokens);
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, UserExportWithoutSignalAndAsrTokensIsNotVits) {
  const fs::path dir = MakePack("my-export-ambiguous", "model.onnx", nullptr, kAsrTokens);
  const auto tts = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_NE(tts.selectedKind, sherpaonnx::TtsModelKind::kVits);
  const auto r = sherpaonnx::DetectModel(dir.string(), std::nullopt);
  EXPECT_NE(r.category, "tts");
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, FolderNameWithVitsStaysTtsEvenWithAsrLookingTokens) {
  const fs::path dir = MakePack("custom-vits-voice", "model.onnx", nullptr, kAsrTokens);
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kVits) << r.error;
  Cleanup(dir);
}

TEST(UnifiedTtsSttCollision, WhisperShapedTokensAreAsrVocabulary) {
  // Whisper vocabularies are base64 tokens with ids ("IQ== 0"), no angle-bracket specials first.
  std::string tokens;
  for (int i = 0; i < 20; ++i) tokens += "QUJD" + std::to_string(i) + "= " + std::to_string(i) + "\n";
  const fs::path dir = MakePack("my-whisper-like-export", "model.onnx", nullptr, tokens);
  const auto r = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  EXPECT_NE(r.selectedKind, sherpaonnx::TtsModelKind::kVits);
  Cleanup(dir);
}
