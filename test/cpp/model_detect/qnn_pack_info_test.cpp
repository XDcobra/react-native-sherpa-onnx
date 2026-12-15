/**
 * Host tests for what a QNN context-binary pack's files say (qnn-pack-info.h) and for the STT
 * detect result that carries it. The SoC comes from the QNN System API only: a stub libQnnSystem
 * (test/cpp/ort/qnn_runtime_stub.cpp) answers with the first 4 bytes of the "context binary"
 * as the SoC model id, so no Qualcomm library and no model data is needed.
 */
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-qnn-binary-info.h"
#include "sherpa-onnx-qnn-pack-info.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-validate-custom.h"
#include "sherpa-onnx-validate-online-stt.h"
#include "sherpa-onnx-validate-stt.h"
#include "model_detect_test_utils.h"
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
  // The QNN role group, never the ONNX slot.
  EXPECT_NE(r.paths.qnn.model.find("model.bin"), std::string::npos);
  EXPECT_TRUE(r.paths.ctcModel.empty());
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
  EXPECT_FALSE(r.paths.qnn.model.empty());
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

// ---- Q6: the QNN role group, from detection and from customConfig ------------------------------

/** Detects a pack written to `dir` (role files with SoC 57, tokens, optional info.txt). */
SttDetectResult DetectPack(const fs::path& dir, const std::vector<std::string>& bins,
                           const std::string& infoTxt) {
  for (const auto& b : bins) WriteBinary(dir / b, 57);
  std::ofstream(dir / "tokens.txt") << "<blk> 0\na 1\n";
  if (!infoTxt.empty()) std::ofstream(dir / "info.txt") << infoTxt;
  return DetectSttModel(std::optional<std::string>(dir.string()), std::optional<std::string>(),
                        std::string("auto"), std::string(""));
}

/** The customConfig a user writes for the same files: the qnn* keys + tokens. */
SttModelPaths CustomPathsLike(const SttDetectResult& r) {
  std::map<std::string, std::string> m = {{"tokens", r.paths.tokens}};
  for (SttQnnRole role : SttQnnRoles(r.selectedKind)) {
    m[SttQnnRoleKey(role)] = SttQnnRolePath(r.paths.qnn, role);
  }
  SttModelPaths p;
  FillSttModelPathsFromStringMap(m, p);
  return p;
}

void ExpectSameAsCustom(const SttDetectResult& r) {
  const SttModelPaths custom = CustomPathsLike(r);
  EXPECT_EQ(SttModelPathsToStringMap(r.paths), SttModelPathsToStringMap(custom));
  EXPECT_TRUE(ValidateSttPaths(r.selectedKind, custom, "custom").ok);
  EXPECT_EQ(CheckSttQnnFiles(SttQnnRoles(r.selectedKind), custom.qnn), "");
}

struct PackCase {
  const char* folder;
  std::vector<std::string> bins;
  const char* info;
  SttModelKind kind;
  std::vector<std::string> order;  // role file names in context-binary order
  bool streaming;
};

TEST_F(QnnPackInfoTest, DetectFillsTheRoleGroupOfEveryFamilyInSherpaOrder) {
  const PackCase cases[] = {
      {"sherpa-onnx-qnn-SM8650-binary-10-seconds-sense-voice-zh-en-ja-ko-yue-int8", {"model.bin"},
       "num_seconds=10s\n", SttModelKind::kSenseVoice, {"model.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-5-seconds-zipformer-ctc-zh-int8", {"model.bin"},
       "num_seconds=5s\n", SttModelKind::kZipformerCtc, {"model.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-parakeet-ctc-0.6b-5s", {"model.bin"}, "num_seconds=5s\n",
       SttModelKind::kNemoCtc, {"model.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-10-seconds-paraformer-zh-int8",
       {"decoder.bin", "predictor.bin", "encoder.bin"}, "num_seconds=10s\n",
       SttModelKind::kParaformer, {"encoder.bin", "predictor.bin", "decoder.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-reazonspeech-zipformer-transducer-ja-10s",
       {"joiner.bin", "encoder.bin", "decoder.bin"}, "num_seconds=10s\n",
       SttModelKind::kTransducer, {"encoder.bin", "decoder.bin", "joiner.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-parakeet-tdt-0.6b-v2-10s",
       {"encoder.bin", "decoder.bin", "joiner.bin"}, "num_seconds=10s\n",
       SttModelKind::kNemoTransducer, {"encoder.bin", "decoder.bin", "joiner.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-x-asr-streaming-zipformer-transducer-zh-en-chunk-size-160ms",
       {"encoder.bin", "decoder.bin", "joiner.bin"}, "chunk_size=160ms\n",
       SttModelKind::kTransducer, {"encoder.bin", "decoder.bin", "joiner.bin"}, true},
      {"sherpa-onnx-qnn-SM8650-binary-nemotron-speech-streaming-en-0.6b-160ms",
       {"encoder.bin", "decoder.bin", "joiner.bin"}, "chunk_size_ms=160ms\n",
       SttModelKind::kNemoTransducer, {"encoder.bin", "decoder.bin", "joiner.bin"}, true},
      {"sherpa-onnx-qnn-SM8650-binary-whisper-tiny", {"decoder.bin", "encoder.bin"}, "",
       SttModelKind::kWhisper, {"encoder.bin", "decoder.bin"}, false},
      {"sherpa-onnx-qnn-SM8650-binary-moonshine-tiny-en-5s", {"encoder.bin", "decoder.bin"},
       "num_seconds=5s\n", SttModelKind::kMoonshine, {"encoder.bin", "decoder.bin"}, false},
  };
  for (const auto& c : cases) {
    TempDir parent(std::string("family-") + std::to_string(static_cast<int>(c.kind)) +
                   (c.streaming ? "-s" : ""));
    const SttDetectResult r = DetectPack(parent.path / c.folder, c.bins, c.info);
    ASSERT_TRUE(r.ok) << c.folder << ": " << r.error;
    EXPECT_EQ(static_cast<int>(r.selectedKind), static_cast<int>(c.kind)) << c.folder;
    const auto binaries = SttQnnContextBinaries(SttQnnRoles(r.selectedKind), r.paths.qnn);
    ASSERT_EQ(binaries.size(), c.order.size()) << c.folder;
    for (size_t i = 0; i < c.order.size(); ++i) {
      EXPECT_EQ(fs::path(binaries[i]).filename().string(), c.order[i]) << c.folder;
    }
    // No ONNX slot carries a context binary.
    const auto map = SttModelPathsToStringMap(r.paths);
    for (const auto& kv : map) {
      if (kv.first.rfind("qnn", 0) == 0 || kv.first == "tokens") continue;
      ADD_FAILURE() << c.folder << ": ONNX slot " << kv.first << " = " << kv.second;
    }
    EXPECT_EQ(r.isStreaming, c.streaming) << c.folder;
    EXPECT_EQ(r.qnn.count("streaming") == 1, c.streaming) << c.folder;
    ExpectSameAsCustom(r);
  }
}

TEST_F(QnnPackInfoTest, InfoTxtStreamingChunk) {
  EXPECT_TRUE(ParseQnnInfoTxt("chunk_size=32\n").streaming);
  EXPECT_FALSE(ParseQnnInfoTxt("chunk_size=32\n").chunkMs.has_value());
  EXPECT_EQ(ParseQnnInfoTxt("chunk_size=160ms\n").chunkMs.value_or(0), 160);
  EXPECT_EQ(ParseQnnInfoTxt("chunk_size_ms=480ms\ntarget=SM8650\n").chunkMs.value_or(0), 480);
  EXPECT_FALSE(ParseQnnInfoTxt("num_seconds=5s\n").streaming);
}

TEST(SttQnnPaths, ValidationTakesTheQnnSetInsteadOfTheOnnxSet) {
  SttModelPaths p;
  p.qnn.model = "/m/model.bin";
  p.tokens = "/m/tokens.txt";
  EXPECT_TRUE(ValidateSttPaths(SttModelKind::kSenseVoice, p, "custom").ok);
  // Mixing with an ONNX key of the kind.
  SttModelPaths mixed = p;
  mixed.ctcModel = "/m/model.onnx";
  auto v = ValidateSttPaths(SttModelKind::kSenseVoice, mixed, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_NE(v.error.find("cannot be mixed"), std::string::npos) << v.error;
  // A role the kind does not take.
  SttModelPaths extra = p;
  extra.qnn.joiner = "/m/joiner.bin";
  v = ValidateSttPaths(SttModelKind::kSenseVoice, extra, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_NE(v.error.find("qnnJoiner"), std::string::npos) << v.error;
  // A kind without a QNN path.
  v = ValidateSttPaths(SttModelKind::kWenetCtc, p, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_NE(v.error.find("no QNN path"), std::string::npos) << v.error;
  // Missing roles and tokens are listed.
  SttModelPaths partial;
  partial.qnn.encoder = "/m/encoder.bin";
  v = ValidateSttPaths(SttModelKind::kParaformer, partial, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_EQ(v.missingRequired,
            (std::vector<std::string>{"qnnPredictor", "qnnDecoder", "tokens"}));
  EXPECT_NE(v.error.find(": missing required paths in its QNN context binaries: qnnPredictor, qnnDecoder, tokens"),
            std::string::npos)
      << v.error;
  // A single model.bin is no paraformer set (sherpa-onnx needs encoder, predictor and decoder).
  SttModelPaths single = p;
  v = ValidateSttPaths(SttModelKind::kParaformer, single, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_NE(v.error.find("takes no single model.bin"), std::string::npos) << v.error;
}

TEST(SttQnnPaths, SchemaOffersTheQnnKeysAsOptional) {
  const auto specs = GetSttPathRequirements(SttModelKind::kTransducer);
  std::vector<std::string> qnn;
  for (const auto& s : specs) {
    if (std::string(s.key).rfind("qnn", 0) == 0) {
      qnn.push_back(s.key);
      EXPECT_FALSE(s.required) << s.key;
    }
  }
  EXPECT_EQ(qnn, (std::vector<std::string>{"qnnEncoder", "qnnDecoder", "qnnJoiner"}));
  for (const auto& s : GetSttPathRequirements(SttModelKind::kWenetCtc)) {
    EXPECT_NE(std::string(s.key).rfind("qnn", 0), 0u) << s.key;
  }
  std::vector<std::string> online;
  for (const auto& s : GetOnlineSttPathRequirements(OnlineSttModelKind::kNemoTransducer)) {
    if (std::string(s.key).rfind("qnn", 0) == 0) online.push_back(s.key);
  }
  EXPECT_EQ(online, (std::vector<std::string>{"qnnEncoder", "qnnDecoder", "qnnJoiner"}));
}

TEST(SttQnnPaths, CustomValidationNeedsEveryContextBinaryAsAFile) {
  TempDir d("custom-files");
  WriteBinary(d.path / "model.bin", 57);
  std::ofstream(d.path / "tokens.txt") << "<blk> 0\n";
  std::map<std::string, std::string> m = {{"qnnModel", (d.path / "model.bin").string()},
                                          {"tokens", (d.path / "tokens.txt").string()}};
  EXPECT_TRUE(ValidateCustomModelPaths("stt", "sense_voice", m, "custom").ok);
  m["qnnModel"] = (d.path / "missing.bin").string();
  auto v = ValidateCustomModelPaths("stt", "sense_voice", m, "custom");
  EXPECT_FALSE(v.ok);
  EXPECT_NE(v.error.find("not an existing file"), std::string::npos) << v.error;
  m["qnnModel"] = d.path.string();  // a directory is no context binary
  EXPECT_FALSE(ValidateCustomModelPaths("stt", "sense_voice", m, "custom").ok);
  // Streaming: the online transducer set.
  for (const char* b : {"encoder.bin", "decoder.bin", "joiner.bin"}) WriteBinary(d.path / b, 57);
  std::map<std::string, std::string> o = {{"qnnEncoder", (d.path / "encoder.bin").string()},
                                          {"qnnDecoder", (d.path / "decoder.bin").string()},
                                          {"qnnJoiner", (d.path / "joiner.bin").string()},
                                          {"tokens", (d.path / "tokens.txt").string()}};
  EXPECT_TRUE(ValidateCustomModelPaths("stt_streaming", "transducer", o, "custom").ok);
  o["encoder"] = (d.path / "encoder.onnx").string();
  EXPECT_FALSE(ValidateCustomModelPaths("stt_streaming", "transducer", o, "custom").ok);
  o.erase("encoder");
  EXPECT_FALSE(ValidateCustomModelPaths("stt_streaming", "zipformer2_ctc", o, "custom").ok);
}

TEST(SttQnnPaths, RoleTableFollowsSherpaOnnxSplitOrder) {
  using R = SttQnnRole;
  EXPECT_EQ(SttQnnRoles(SttModelKind::kSenseVoice), (std::vector<R>{R::kModel}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kZipformerCtc), (std::vector<R>{R::kModel}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kNemoCtc), (std::vector<R>{R::kModel}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kParaformer),
            (std::vector<R>{R::kEncoder, R::kPredictor, R::kDecoder}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kTransducer),
            (std::vector<R>{R::kEncoder, R::kDecoder, R::kJoiner}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kNemoTransducer),
            (std::vector<R>{R::kEncoder, R::kDecoder, R::kJoiner}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kWhisper), (std::vector<R>{R::kEncoder, R::kDecoder}));
  EXPECT_EQ(SttQnnRoles(SttModelKind::kMoonshine), (std::vector<R>{R::kEncoder, R::kDecoder}));
  for (SttModelKind k : {SttModelKind::kWenetCtc, SttModelKind::kMoonshineV2, SttModelKind::kCanary,
                         SttModelKind::kFunAsrNano, SttModelKind::kToneCtc}) {
    EXPECT_FALSE(SttHasQnnPath(k));
  }
  EXPECT_TRUE(OnlineSttHasQnnPath(OnlineSttModelKind::kTransducer));
  EXPECT_TRUE(OnlineSttHasQnnPath(OnlineSttModelKind::kNemoTransducer));
  EXPECT_FALSE(OnlineSttHasQnnPath(OnlineSttModelKind::kParaformer));
  EXPECT_FALSE(OnlineSttHasQnnPath(OnlineSttModelKind::kZipformer2Ctc));
}

TEST(SttQnnPaths, EveryUpstreamQnnPackStructureDetectsItsKindWithTheQnnRoles) {
  const std::string dir = std::string(QNN_FIXTURE_DIR) + "/..";
  std::string err;
  auto blocks = model_detect_test::ParseAsrStructureFile(dir + "/qnn-asr-models-structure.txt", &err);
  ASSERT_TRUE(err.empty()) << err;
  auto expected = model_detect_test::ParseAsrExpectedCsv(dir + "/qnn-asr-models-expected.csv", &err);
  ASSERT_TRUE(err.empty()) << err;
  int checked = 0;
  for (const auto& block : blocks) {
    auto it = expected.find(block.assetName);
    if (it == expected.end()) continue;
    const SttModelKind kind = model_detect_test::SttKindFromString(it->second);
    auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
    auto r = DetectSttModelFromFileList(files, block.modelDir, "auto", std::nullopt);
    ASSERT_TRUE(r.ok) << block.assetName << ": " << r.error;
    EXPECT_EQ(static_cast<int>(r.selectedKind), static_cast<int>(kind)) << block.assetName;
    for (SttQnnRole role : SttQnnRoles(r.selectedKind)) {
      EXPECT_FALSE(SttQnnRolePath(r.paths.qnn, role).empty()) << block.assetName << " " << SttQnnRoleKey(role);
    }
    EXPECT_TRUE(r.paths.ctcModel.empty() && r.paths.paraformerModel.empty() && r.paths.encoder.empty())
        << block.assetName;
    ++checked;
  }
  EXPECT_GT(checked, 900);
}

TEST_F(QnnPackInfoTest, TwoGraphPacksTakeTheirFamilyFromTheFilesNotTheName) {
  // Whisper packs have no info.txt; Moonshine packs state num_seconds (upstream export workflows).
  // The folder name says the opposite here: the files decide.
  {
    TempDir parent("two-graph-whisper");
    const SttDetectResult r = DetectPack(parent.path / "sherpa-onnx-qnn-SM8650-binary-moonshine-x",
                                         {"encoder.bin", "decoder.bin"}, "");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(static_cast<int>(r.selectedKind), static_cast<int>(SttModelKind::kWhisper));
  }
  {
    TempDir parent("two-graph-moonshine");
    const SttDetectResult r = DetectPack(parent.path / "sherpa-onnx-qnn-SM8650-binary-whisper-x",
                                         {"encoder.bin", "decoder.bin"}, "num_seconds=5s\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(static_cast<int>(r.selectedKind), static_cast<int>(SttModelKind::kMoonshine));
  }
  {
    // An info.txt without a window: the files do not decide, and detection does not guess...
    TempDir parent("two-graph-undecided");
    const fs::path dir = parent.path / "sherpa-onnx-qnn-SM8650-binary-moonshine-y";
    const SttDetectResult r = DetectPack(dir, {"encoder.bin", "decoder.bin"}, "target=aarch64-android\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.error.find("Whisper or Moonshine"), std::string::npos) << r.error;
    EXPECT_FALSE(r.qnn.empty());  // the pack structure is still reported
    // ...but an explicit model type names it.
    const SttDetectResult named = DetectSttModel(std::optional<std::string>(dir.string()),
                                                 std::optional<std::string>(), std::string("moonshine"),
                                                 std::string(""));
    ASSERT_TRUE(named.ok) << named.error;
    EXPECT_EQ(static_cast<int>(named.selectedKind), static_cast<int>(SttModelKind::kMoonshine));
    EXPECT_FALSE(named.paths.qnn.encoder.empty());
  }
  {
    // A predictor makes a paraformer, whatever the name.
    TempDir parent("three-graph-paraformer");
    const SttDetectResult r = DetectPack(parent.path / "sherpa-onnx-qnn-SM8650-binary-some-model",
                                         {"encoder.bin", "predictor.bin", "decoder.bin"}, "num_seconds=5s\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(static_cast<int>(r.selectedKind), static_cast<int>(SttModelKind::kParaformer));
  }
}

}  // namespace
