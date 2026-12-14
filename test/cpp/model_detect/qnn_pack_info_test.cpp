/**
 * Host tests for what a QNN context-binary pack's files say (qnn-pack-info.h) and for the STT
 * detect result that carries it. The SoC comes from the QNN System API only: a stub libQnnSystem
 * (test/cpp/ort/qnn_runtime_stub.cpp) answers with the first 4 bytes of the "context binary"
 * as the SoC model id, so no Qualcomm library and no model data is needed.
 */
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-qnn-binary-info.h"
#include "sherpa-onnx-qnn-pack-info.h"
#include "ort/QnnRuntime.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef QNN_FIXTURE_DIR
#error "QNN_FIXTURE_DIR must be defined"
#endif
#ifndef QNN_STUB_LIB
#error "QNN_STUB_LIB must be defined"
#endif

namespace {

namespace fs = std::filesystem;
using namespace sherpaonnx;
using namespace sherpaonnx::model_detect;

std::string Fixture(const std::string& name) { return std::string(QNN_FIXTURE_DIR) + "/" + name; }

/** A file whose first 4 bytes (little endian) are `soc_id`; the stub system library reports them. */
void WriteBinary(const fs::path& p, uint32_t soc_id) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out.write(reinterpret_cast<const char*>(&soc_id), 4);
  out << std::string(256, 'x');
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

class QnnPackInfoTest : public ::testing::Test {
 protected:
  void SetUp() override { SetQnnSystemLibraryForTesting(QNN_STUB_LIB); }
  void TearDown() override {
    SetQnnSystemLibraryForTesting("");
    unsetenv("QNN_STUB_SYSTEM_MODE");
  }
};

TEST(QnnSocNames, FollowQnnSocModelOfQairt) {
  // Qnn_SocModel_t of QAIRT 2.43.1: 30 is SM8350, 35 is SM7325 (upstream sherpa-onnx's script says
  // 35 is SM8350, which the header contradicts). The one table is ort/QnnRuntime.cpp.
  EXPECT_STREQ(sherpa_onnx::FindQnnSocById(30)->name, "SM8350");
  EXPECT_STREQ(sherpa_onnx::FindQnnSocById(36)->name, "SM8450");
  EXPECT_STREQ(sherpa_onnx::FindQnnSocById(57)->name, "SM8650");
  EXPECT_STREQ(sherpa_onnx::FindQnnSocById(87)->name, "SM8850");
  EXPECT_EQ(sherpa_onnx::FindQnnSocById(35), nullptr);
  EXPECT_EQ(sherpa_onnx::FindQnnSocById(0), nullptr);
}

TEST_F(QnnPackInfoTest, SocFromTheSystemApi) {
  TempDir d("api");
  WriteBinary(d.path / "model.bin", 57);
  const QnnBinaryInfo b = ReadQnnBinaryInfo((d.path / "model.bin").string());
  EXPECT_EQ(b.status, "ok");
  EXPECT_EQ(b.socModelId.value_or(0), 57u);
}

TEST_F(QnnPackInfoTest, ZeroInfoSizeStillReadsV3) {
  // binaryInfoSize is the metadata size, 0 on real 2.40 runtimes; the version decides.
  TempDir d("zero");
  WriteBinary(d.path / "model.bin", 57);
  setenv("QNN_STUB_SYSTEM_MODE", "zero_info_size", 1);
  const QnnBinaryInfo b = ReadQnnBinaryInfo((d.path / "model.bin").string());
  unsetenv("QNN_STUB_SYSTEM_MODE");
  EXPECT_EQ(b.status, "ok");
  ASSERT_TRUE(b.socModelId.has_value());
  EXPECT_EQ(*b.socModelId, 57u);
}

TEST_F(QnnPackInfoTest, EveryFailureIsAStatusNotACrash) {
  TempDir d("fail");
  WriteBinary(d.path / "model.bin", 57);
  const std::string path = (d.path / "model.bin").string();
  struct Case { const char* mode; const char* status; } cases[] = {
      {"no_providers", "no_provider"}, {"create_fails", "info_failed"},
      {"info_fails", "info_failed"},   {"v2", "soc_not_in_binary_info"},
  };
  for (const auto& c : cases) {
    setenv("QNN_STUB_SYSTEM_MODE", c.mode, 1);
    const QnnBinaryInfo b = ReadQnnBinaryInfo(path);
    EXPECT_EQ(b.status, c.status) << c.mode;
    EXPECT_FALSE(b.socModelId.has_value()) << c.mode;
  }
  unsetenv("QNN_STUB_SYSTEM_MODE");
  EXPECT_EQ(ReadQnnBinaryInfo((d.path / "missing.bin").string()).status, "unreadable_file");
  std::ofstream(d.path / "empty.bin").close();
  EXPECT_EQ(ReadQnnBinaryInfo((d.path / "empty.bin").string()).status, "unreadable_file");
}

TEST(QnnPackInfoNoRuntime, WithoutTheLibraryThereIsNoSocAndAReason) {
  SetQnnSystemLibraryForTesting("/nonexistent/libQnnSystem.so");
  TempDir d("nolib");
  WriteBinary(d.path / "model.bin", 57);
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "model.bin").string()}, "");
  SetQnnSystemLibraryForTesting("");
  ASSERT_TRUE(info.Found());  // the structure needs no runtime
  EXPECT_FALSE(info.socModel.has_value());
  EXPECT_FALSE(info.socModelId.has_value());
  EXPECT_EQ(info.binaryInfo, "library_missing");
  EXPECT_FALSE(info.binaryInfoDetail.empty());  // dlerror()
}

TEST_F(QnnPackInfoTest, InfoTxt) {
  EXPECT_EQ(ParseQnnInfoTxt("model_name=x\nnum_seconds=5s\n").numSeconds.value_or(0), 5.0);
  EXPECT_EQ(ParseQnnInfoTxt("num_seconds=12\n").numSeconds.value_or(0), 12.0);
  EXPECT_EQ(ParseQnnInfoTxt("num_frames=100\n").numFrames.value_or(0), 100);
  EXPECT_FALSE(ParseQnnInfoTxt("num_seconds=abc\nnum_frames=-3\n").numSeconds.has_value());
  EXPECT_FALSE(ParseQnnInfoTxt("num_frames=-3\n").numFrames.has_value());
  EXPECT_FALSE(ParseQnnInfoTxt("").numSeconds.has_value());
}

TEST_F(QnnPackInfoTest, PackFromFiles) {
  TempDir d("pack");
  WriteBinary(d.path / "encoder.bin", 57);
  WriteBinary(d.path / "decoder.bin", 57);
  CopyTo(Fixture("info-num-seconds.txt"), d.path / "info.txt");
  const QnnPackInfo info = ReadQnnPackInfo(
      {(d.path / "decoder.bin").string(), (d.path / "encoder.bin").string()}, (d.path / "info.txt").string());
  ASSERT_TRUE(info.Found());
  EXPECT_EQ(info.binaryInfo, "ok");
  EXPECT_EQ(info.socModel.value_or(""), "SM8650");
  EXPECT_EQ(info.socModelId.value_or(0), 57u);
  EXPECT_EQ(info.inputWindowSec.value_or(0), 5.0);
  ASSERT_EQ(info.contextBinaries.size(), 2u);
  EXPECT_NE(info.contextBinaries[0].find("encoder.bin"), std::string::npos);  // role order
  const auto m = QnnPackInfoToMap(info);
  EXPECT_EQ(m.at("socModel"), "SM8650");
  EXPECT_EQ(m.at("binaryInfo"), "ok");
  EXPECT_EQ(m.at("inputWindowSec"), "5");
  EXPECT_EQ(m.count("inputFrames"), 0u);
}

TEST_F(QnnPackInfoTest, AnIdOutsideTheTableKeepsTheIdButNoName) {
  TempDir d("unknown-id");
  WriteBinary(d.path / "model.bin", 35);  // SM7325 in QAIRT: not a SoC of the SDK's table
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "model.bin").string()}, "");
  EXPECT_EQ(info.binaryInfo, "ok");
  EXPECT_EQ(info.socModelId.value_or(0), 35u);
  EXPECT_FALSE(info.socModel.has_value());
}

TEST_F(QnnPackInfoTest, MixedSocsNameNoSoc) {
  TempDir d("mixed");
  WriteBinary(d.path / "encoder.bin", 57);
  WriteBinary(d.path / "decoder.bin", 36);
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "encoder.bin").string(), (d.path / "decoder.bin").string()}, "");
  EXPECT_TRUE(info.Found());
  EXPECT_FALSE(info.socModel.has_value());
  EXPECT_EQ(info.binaryInfo, "mixed_soc");
}

TEST_F(QnnPackInfoTest, StructureNeedsRoleNamesOrInfoTxt) {
  TempDir d("structure");
  WriteBinary(d.path / "voices.bin", 57);
  EXPECT_FALSE(ReadQnnPackInfo({(d.path / "voices.bin").string()}, "").Found());
  CopyTo(Fixture("info-num-frames.txt"), d.path / "info.txt");
  EXPECT_TRUE(ReadQnnPackInfo({(d.path / "voices.bin").string()}, (d.path / "info.txt").string()).Found());
  EXPECT_FALSE(ReadQnnPackInfo({}, (d.path / "info.txt").string()).Found());
}

TEST_F(QnnPackInfoTest, CommaInAPathIsSkippedAndHugeInfoTxtIsCapped) {
  TempDir d("comma");
  WriteBinary(d.path / "model,x.bin", 57);
  EXPECT_FALSE(ReadQnnPackInfo({(d.path / "model,x.bin").string()}, "").Found());
  WriteBinary(d.path / "model.bin", 57);
  std::ofstream(d.path / "info.txt") << std::string(200000, '\n') << "num_seconds=5s\n";
  const QnnPackInfo info = ReadQnnPackInfo({(d.path / "model.bin").string()}, (d.path / "info.txt").string());
  EXPECT_TRUE(info.Found());
  EXPECT_FALSE(info.inputWindowSec.has_value());  // beyond the 64 KiB read
}

TEST_F(QnnPackInfoTest, DetectPutsModelBinIntoTheSlotAndReportsFacts) {
  TempDir parent("detect");
  const fs::path dir = parent.path / "sherpa-onnx-qnn-SM8650-binary-1-seconds-zipformer-ctc-zh-2025-07-03-int8";
  WriteBinary(dir / "model.bin", 57);
  CopyTo(Fixture("info-num-frames.txt"), dir / "info.txt");
  std::ofstream(dir / "tokens.txt") << "<blk> 0\na 1\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.paths.ctcModel.find("model.bin"), std::string::npos);
  EXPECT_EQ(r.qnn.at("socModel"), "SM8650");
  EXPECT_EQ(r.qnn.at("htpArch"), "V75");
  EXPECT_EQ(r.qnn.at("binaryInfo"), "ok");
  EXPECT_EQ(r.qnn.at("inputFrames"), "100");
  EXPECT_EQ(r.qnn.count("inputWindowSec"), 0u);  // the pack states frames only: no seconds invented
  EXPECT_NE(r.qnn.at("contextBinaries").find("model.bin"), std::string::npos);
}

TEST_F(QnnPackInfoTest, DetectTakesTheSocFromTheFileNotTheFolderName) {
  TempDir parent("detect-name");
  const fs::path dir = parent.path / "sherpa-onnx-qnn-SM8650-binary-1-seconds-zipformer-ctc-zh";
  WriteBinary(dir / "model.bin", 36);
  std::ofstream(dir / "tokens.txt") << "<blk> 0\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_EQ(r.qnn.at("socModel"), "SM8450");
}

TEST_F(QnnPackInfoTest, DetectFindsAPackOneFolderBelow) {
  TempDir parent("detect-nested");
  const fs::path dir = parent.path / "extracted";
  const fs::path inner = dir / "sherpa-onnx-qnn-SM8650-binary-1-seconds-zipformer-ctc-zh";
  WriteBinary(inner / "model.bin", 57);
  CopyTo(Fixture("info-num-frames.txt"), inner / "info.txt");
  std::ofstream(inner / "tokens.txt") << "<blk> 0\na 1\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_EQ(r.qnn.at("socModel"), "SM8650");
  EXPECT_EQ(r.qnn.at("inputFrames"), "100");
  EXPECT_FALSE(r.paths.ctcModel.empty());
}

TEST_F(QnnPackInfoTest, DetectIgnoresAnUnrelatedBin) {
  TempDir parent("detect-bin");
  const fs::path dir = parent.path / "sherpa-onnx-some-model";
  fs::create_directories(dir);
  WriteBinary(dir / "voices.bin", 57);
  std::ofstream(dir / "tokens.txt") << "<blk> 0\n";
  const SttDetectResult r = DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(), std::string("auto"), std::string(""));
  EXPECT_TRUE(r.qnn.empty());
  EXPECT_TRUE(r.paths.ctcModel.empty());
}

}  // namespace
