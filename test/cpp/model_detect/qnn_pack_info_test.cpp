/**
 * Host tests for what a QNN context-binary pack's files say (qnn-pack-info.h) and for the STT
 * detect result that carries it. Fixtures: the first 192 bytes of real context binaries (header
 * only, no model data) and the `info.txt` files of real packs.
 */
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-qnn-pack-info.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef QNN_FIXTURE_DIR
#error "QNN_FIXTURE_DIR must be defined"
#endif

namespace {

namespace fs = std::filesystem;
using namespace sherpaonnx;
using namespace sherpaonnx::model_detect;

std::string Fixture(const std::string& name) { return std::string(QNN_FIXTURE_DIR) + "/" + name; }

std::vector<uint8_t> ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void CopyTo(const std::string& from, const fs::path& to) {
  fs::create_directories(to.parent_path());
  fs::copy_file(from, to, fs::copy_options::overwrite_existing);
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& name) {
    path = fs::temp_directory_path() / ("qnn_pack_info_test_" + name);
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() { fs::remove_all(path); }
};

TEST(QnnPackInfo, SocIdOfRealHeaders) {
  struct Case { const char* file; uint32_t id; const char* soc; const char* arch; } cases[] = {
      {"header-SM8450-moonshine-encoder.bin", 36, "SM8450", "V69"},
      {"header-SM8550-moonshine-encoder.bin", 43, "SM8550", "V73"},
      {"header-SM8650-moonshine-encoder.bin", 57, "SM8650", "V75"},
      {"header-SM8750-moonshine-encoder.bin", 69, "SM8750", "V79"},
      {"header-SM8850-moonshine-encoder.bin", 87, "SM8850", "V81"},
      {"header-SM8650-zipformer-ctc-model.bin", 57, "SM8650", "V75"},
      {"header-SM8650-whisper-decoder.bin", 57, "SM8650", "V75"},
  };
  for (const auto& c : cases) {
    uint32_t id = 0;
    ASSERT_TRUE(ReadQnnContextBinarySocId(Fixture(c.file), &id)) << c.file;
    EXPECT_EQ(id, c.id) << c.file;
    const QnnSocEntry* e = FindQnnSocById(id);
    ASSERT_NE(e, nullptr) << c.file;
    EXPECT_STREQ(e->soc, c.soc);
    EXPECT_STREQ(e->htpArch, c.arch);
  }
}

TEST(QnnPackInfo, RejectsWhatIsNotAContextBinary) {
  std::vector<uint8_t> bytes = ReadAll(Fixture("header-SM8650-moonshine-encoder.bin"));
  ASSERT_EQ(bytes.size(), 192u);
  uint32_t id = 0;
  EXPECT_TRUE(ParseQnnContextBinarySocId(bytes.data(), bytes.size(), &id));
  EXPECT_FALSE(ParseQnnContextBinarySocId(bytes.data(), 191, &id));  // too short
  bytes[3] = 9;                                                       // wrong magic
  EXPECT_FALSE(ParseQnnContextBinarySocId(bytes.data(), bytes.size(), &id));
  EXPECT_FALSE(ReadQnnContextBinarySocId(Fixture("does-not-exist.bin"), &id));
  EXPECT_EQ(FindQnnSocById(9999), nullptr);
}

TEST(QnnPackInfo, InfoTxt) {
  EXPECT_EQ(ParseQnnInfoTxt("model_name=x\nnum_seconds=5s\n").numSeconds.value_or(0), 5.0);
  EXPECT_EQ(ParseQnnInfoTxt("num_seconds=12\n").numSeconds.value_or(0), 12.0);
  EXPECT_EQ(ParseQnnInfoTxt("num_frames=100\n").numFrames.value_or(0), 100);
  EXPECT_FALSE(ParseQnnInfoTxt("num_seconds=abc\nnum_frames=-3\n").numSeconds.has_value());
  EXPECT_FALSE(ParseQnnInfoTxt("num_frames=-3\n").numFrames.has_value());
  EXPECT_FALSE(ParseQnnInfoTxt("").numSeconds.has_value());
}

TEST(QnnPackInfo, PackFromFiles) {
  TempDir d("pack");
  CopyTo(Fixture("header-SM8650-moonshine-encoder.bin"), d.path / "encoder.bin");
  CopyTo(Fixture("header-SM8650-moonshine-encoder.bin"), d.path / "decoder.bin");
  CopyTo(Fixture("info-num-seconds.txt"), d.path / "info.txt");
  const QnnPackInfo info = ReadQnnPackInfo(
      {(d.path / "decoder.bin").string(), (d.path / "encoder.bin").string()}, (d.path / "info.txt").string());
  ASSERT_TRUE(info.Found());
  EXPECT_EQ(info.socModel.value_or(""), "SM8650");
  EXPECT_EQ(info.htpArch.value_or(""), "V75");
  EXPECT_EQ(info.inputWindowSec.value_or(0), 5.0);
  ASSERT_EQ(info.contextBinaries.size(), 2u);
  EXPECT_NE(info.contextBinaries[0].find("encoder.bin"), std::string::npos);  // role order
  const auto m = QnnPackInfoToMap(info);
  EXPECT_EQ(m.at("socModel"), "SM8650");
  EXPECT_EQ(m.at("inputWindowSec"), "5");
  EXPECT_EQ(m.count("inputFrames"), 0u);
}

TEST(QnnPackInfo, MixedSocsNameNoSoc) {
  TempDir d("mixed");
  CopyTo(Fixture("header-SM8650-moonshine-encoder.bin"), d.path / "encoder.bin");
  CopyTo(Fixture("header-SM8450-moonshine-encoder.bin"), d.path / "decoder.bin");
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "encoder.bin").string(), (d.path / "decoder.bin").string()}, "");
  EXPECT_TRUE(info.Found());
  EXPECT_FALSE(info.socModel.has_value());
  EXPECT_FALSE(info.inputWindowSec.has_value());
}

TEST(QnnPackInfo, NoContextBinaryNoInfo) {
  TempDir d("none");
  std::ofstream(d.path / "voices.bin") << std::string(500, 'x');
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "voices.bin").string()}, "");
  EXPECT_FALSE(info.Found());
  EXPECT_TRUE(QnnPackInfoToMap(info).empty());
}

TEST(QnnPackInfo, DetectPutsModelBinIntoTheSlotAndReportsFacts) {
  TempDir parent("detect");
  const fs::path dir = parent.path / "sherpa-onnx-qnn-SM8650-binary-1-seconds-zipformer-ctc-zh-2025-07-03-int8";
  CopyTo(Fixture("header-SM8650-zipformer-ctc-model.bin"), dir / "model.bin");
  CopyTo(Fixture("info-num-frames.txt"), dir / "info.txt");
  std::ofstream(dir / "tokens.txt") << "<blk> 0\na 1\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.paths.ctcModel.empty());
  EXPECT_NE(r.paths.ctcModel.find("model.bin"), std::string::npos);
  EXPECT_EQ(r.qnn.at("socModel"), "SM8650");
  EXPECT_EQ(r.qnn.at("htpArch"), "V75");
  EXPECT_EQ(r.qnn.at("inputFrames"), "100");
  EXPECT_EQ(r.qnn.count("inputWindowSec"), 0u);  // the pack states frames only: no seconds invented
  EXPECT_NE(r.qnn.at("contextBinaries").find("model.bin"), std::string::npos);
}

TEST(QnnPackInfo, DetectIgnoresAnUnrelatedBin) {
  TempDir parent("detect-bin");
  const fs::path dir = parent.path / "sherpa-onnx-qnn-SM8650-binary-1-seconds-zipformer-ctc-zh";
  fs::create_directories(dir);
  std::ofstream(dir / "model.bin") << std::string(500, 'x');  // not a context binary
  std::ofstream(dir / "tokens.txt") << "<blk> 0\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_TRUE(r.qnn.empty());
  EXPECT_TRUE(r.paths.ctcModel.empty());
  EXPECT_TRUE(r.paths.paraformerModel.empty());
}

}  // namespace
