/**
 * Host tests for onnx-model-metadata (metadata scan without ORT) and the
 * speaker count of DetectTtsModel.
 */
#include "fake_onnx_model.h"
#include "onnx-model-metadata.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-tts-accepts-text.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>

namespace {

namespace fs = std::filesystem;
using sherpaonnx::model_detect::ReadOnnxMetadataInt;
using sherpaonnx::model_detect::ReadOnnxMetadataProps;
using sherpaonnx::model_detect::ReadSupertonicVoiceStyleSpeakerCount;

using fake_onnx::Entry;
using fake_onnx::PutLengthDelimited;
using fake_onnx::TempDir;
using fake_onnx::WriteFile;

std::string FakeModel(const std::string& nSpeakers) {
  return fake_onnx::FakeOnnxModel({{"sample_rate", "22050"}, {"n_speakers", nSpeakers}});
}

}  // namespace

TEST(OnnxModelMetadata, ReadsPropsAfterLargeGraph) {
  const fs::path dir = TempDir("props");
  const fs::path model = dir / "model.onnx";
  WriteFile(model, FakeModel("904"));

  std::unordered_map<std::string, std::string> props;
  ASSERT_TRUE(ReadOnnxMetadataProps(model.string(), &props));
  EXPECT_EQ(props["sample_rate"], "22050");
  EXPECT_EQ(props["n_speakers"], "904");
  EXPECT_EQ(ReadOnnxMetadataInt(model.string(), "n_speakers", -1), 904);
  EXPECT_EQ(ReadOnnxMetadataInt(model.string(), "missing", -1), -1);
  fs::remove_all(dir);
}

TEST(OnnxModelMetadata, RejectsTruncatedOrMissingFile) {
  const fs::path dir = TempDir("truncated");
  const fs::path model = dir / "model.onnx";
  std::string bytes = FakeModel("2");
  WriteFile(model, bytes.substr(0, bytes.size() - 3));

  std::unordered_map<std::string, std::string> props;
  EXPECT_FALSE(ReadOnnxMetadataProps(model.string(), &props));
  EXPECT_EQ(ReadOnnxMetadataInt(model.string(), "n_speakers", -1), -1);
  EXPECT_EQ(ReadOnnxMetadataInt((dir / "none.onnx").string(), "n_speakers", -1), -1);
  fs::remove_all(dir);
}

TEST(OnnxModelMetadata, NonIntegerValueFallsBack) {
  const fs::path dir = TempDir("nonint");
  const fs::path model = dir / "model.onnx";
  WriteFile(model, FakeModel("many"));
  EXPECT_EQ(ReadOnnxMetadataInt(model.string(), "n_speakers", -1), -1);
  fs::remove_all(dir);
}

TEST(OnnxModelMetadata, SupertonicVoiceStyleHeader) {
  const fs::path dir = TempDir("supertonic");
  const int64_t good[6] = {10, 50, 256, 10, 8, 16};
  WriteFile(dir / "voice.bin",
            std::string(reinterpret_cast<const char*>(good), sizeof(good)) +
                std::string(64, '\0'));
  EXPECT_EQ(ReadSupertonicVoiceStyleSpeakerCount((dir / "voice.bin").string()), 10);

  const int64_t mismatch[6] = {10, 50, 256, 9, 8, 16};
  WriteFile(dir / "bad.bin",
            std::string(reinterpret_cast<const char*>(mismatch), sizeof(mismatch)));
  EXPECT_EQ(ReadSupertonicVoiceStyleSpeakerCount((dir / "bad.bin").string()), -1);
  EXPECT_EQ(ReadSupertonicVoiceStyleSpeakerCount((dir / "none.bin").string()), -1);
  fs::remove_all(dir);
}

TEST(OnnxModelMetadata, DetectTtsModelReportsVitsSpeakerCount) {
  const fs::path dir = TempDir("vits-piper-en_US-libritts_r-medium");
  WriteFile(dir / "en_US-libritts_r-medium.onnx", FakeModel("904"));
  WriteFile(dir / "tokens.txt", "_ 0\na 1\n");
  fs::create_directories(dir / "espeak-ng-data");
  WriteFile(dir / "espeak-ng-data" / "phontab", "x");

  const auto result =
      sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "auto", "");
  ASSERT_TRUE(result.ok) << result.error;
  EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kVits);
  EXPECT_EQ(result.numSpeakers, 904);
  fs::remove_all(dir);
}

// --- TtsAcceptsText: lexicon / engine kind / VITS metadata "frontend" ---

namespace {

std::string ModelWithFrontend(const std::string& frontend, bool withKey = true) {
  std::string m;
  PutLengthDelimited(&m, 7, std::string(4096, 'g'));
  if (withKey) PutLengthDelimited(&m, 14, Entry("frontend", frontend));
  PutLengthDelimited(&m, 14, Entry("language", "English"));
  return m;
}

}  // namespace

TEST(TtsAcceptsText, VitsWithCharactersFrontendAcceptsTextWithoutLexicon) {
  const fs::path dir = TempDir("characters");
  WriteFile(dir / "model.onnx", ModelWithFrontend("characters"));
  EXPECT_TRUE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kVits, "",
                                         (dir / "model.onnx").string()));
}

TEST(TtsAcceptsText, VitsWithoutFrontendKeyOrOtherValueNeedsALexicon) {
  const fs::path dir = TempDir("nofrontend");
  WriteFile(dir / "none.onnx", ModelWithFrontend("", false));
  WriteFile(dir / "other.onnx", ModelWithFrontend("phonemes"));
  EXPECT_FALSE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kVits, "",
                                          (dir / "none.onnx").string()));
  EXPECT_FALSE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kVits, "",
                                          (dir / "other.onnx").string()));
}

TEST(TtsAcceptsText, UnreadableVitsModelCountsAsNoCharacterFrontend) {
  const fs::path dir = TempDir("unreadable");
  WriteFile(dir / "broken.onnx", std::string("\x0a\xff\xff\xff\xff\x0f", 6));
  std::string error;
  EXPECT_FALSE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kVits, "",
                                          (dir / "broken.onnx").string(), &error));
  EXPECT_FALSE(error.empty());
  error.clear();
  EXPECT_FALSE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kVits, "",
                                          (dir / "missing.onnx").string(), &error));
  EXPECT_FALSE(error.empty());
}

TEST(TtsAcceptsText, LexiconAlwaysAcceptsAndSkipsTheMetadataRead) {
  // The model path does not exist: with a lexicon it must not be touched.
  for (auto kind : {sherpaonnx::TtsModelKind::kVits, sherpaonnx::TtsModelKind::kMatcha,
                    sherpaonnx::TtsModelKind::kKokoro, sherpaonnx::TtsModelKind::kKitten,
                    sherpaonnx::TtsModelKind::kZipvoice}) {
    std::string error;
    EXPECT_TRUE(sherpaonnx::TtsAcceptsText(kind, "lexicon.txt", "/nonexistent.onnx", &error));
    EXPECT_TRUE(error.empty());
  }
}

TEST(TtsAcceptsText, PocketAndSupertonicNeverNeedALexicon) {
  EXPECT_TRUE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kPocket, "", ""));
  EXPECT_TRUE(sherpaonnx::TtsAcceptsText(sherpaonnx::TtsModelKind::kSupertonic, "", ""));
}

TEST(TtsAcceptsText, OtherEnginesNeedALexicon) {
  const fs::path dir = TempDir("others");
  WriteFile(dir / "model.onnx", ModelWithFrontend("characters"));  // only VITS reads "frontend"
  const std::string path = (dir / "model.onnx").string();
  for (auto kind : {sherpaonnx::TtsModelKind::kMatcha, sherpaonnx::TtsModelKind::kKokoro,
                    sherpaonnx::TtsModelKind::kKitten, sherpaonnx::TtsModelKind::kZipvoice,
                    sherpaonnx::TtsModelKind::kUnknown}) {
    EXPECT_FALSE(sherpaonnx::TtsAcceptsText(kind, "", path));
  }
}

// A bundled piper pack (no "frontend" key, no lexicon file): plain text needs a lexicon, on every
// platform alike. The detect result carries the pack's own lexicon file when one sits in the
// folder, and that is what turns acceptsText on (a folder that got one copied next to the model
// accepts text, a read-only bundle without one does not).
TEST(TtsAcceptsText, PiperPackAcceptsTextOnlyThroughALexiconInItsFolder) {
  const fs::path dir = TempDir("vits-piper-en_US-lessac-low");
  WriteFile(dir / "model.onnx",
            fake_onnx::FakeOnnxModel({{"model_type", "vits"}, {"comment", "piper"},
                                      {"has_espeak", "1"}, {"language", "English"}}));
  WriteFile(dir / "tokens.txt", "_ 0\na 1\n");
  fs::create_directories(dir / "espeak-ng-data");
  WriteFile(dir / "espeak-ng-data" / "phontab", "x");

  auto bare = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "vits", "");
  ASSERT_TRUE(bare.ok) << bare.error;
  EXPECT_TRUE(bare.paths.lexicon.empty());
  EXPECT_FALSE(sherpaonnx::TtsAcceptsText(bare.selectedKind, bare.paths.lexicon,
                                          bare.paths.ttsModel));

  WriteFile(dir / "lexicon-en-us.txt", "hello h e l o\n");
  auto withLexicon = sherpaonnx::DetectTtsModel(dir.string(), std::nullopt, "vits", "");
  ASSERT_TRUE(withLexicon.ok) << withLexicon.error;
  EXPECT_FALSE(withLexicon.paths.lexicon.empty());
  EXPECT_TRUE(sherpaonnx::TtsAcceptsText(withLexicon.selectedKind, withLexicon.paths.lexicon,
                                         withLexicon.paths.ttsModel));
  fs::remove_all(dir);
}

TEST(OnnxModelMetadata, CacheReadsAFileOnce) {
  const fs::path dir = TempDir("cache");
  const fs::path model = dir / "model.onnx";
  WriteFile(model, fake_onnx::FakeOnnxModel({{"model_type", "vits"}, {"n_speakers", "7"}}));

  sherpaonnx::model_detect::OnnxMetadataCache cache;
  EXPECT_EQ(cache.Props(model.string()).at("model_type"), "vits");
  // Removing the file proves later lookups come from the cache, not from disk.
  fs::remove(model);
  EXPECT_EQ(cache.Int(model.string(), "n_speakers", -1), 7);
  EXPECT_EQ(cache.Int(model.string(), "missing", -1), -1);
  EXPECT_TRUE(cache.Props("").empty());
  EXPECT_TRUE(cache.Props((dir / "none.onnx").string()).empty());
  fs::remove_all(dir);
}
