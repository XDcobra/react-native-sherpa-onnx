/**
 * Host tests: name hints of the STT and TTS detectors come from the model folder name and
 * the file names, never from parent directories. A parent folder such as "vad-cache" or
 * "sense-archive" must not change what the pack inside it is.
 */
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-detect.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using sherpaonnx::model_detect::FileEntry;

std::vector<FileEntry> Files(const std::string& dir, const std::vector<std::string>& names) {
  std::vector<FileEntry> out;
  for (const auto& n : names) {
    std::string lower = n;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    out.push_back({dir + "/" + n, n, lower, 1000});
  }
  return out;
}

const std::vector<std::string> kTransducerFiles = {
    "encoder-epoch-99-avg-1.onnx", "decoder-epoch-99-avg-1.onnx",
    "joiner-epoch-99-avg-1.onnx", "tokens.txt"};

}  // namespace

TEST(DetectParentPathHints, ParentVadFolderDoesNotRefuseSttPack) {
  const std::string dir = "/models/vad-cache/my-zipformer-en";
  const auto r = sherpaonnx::DetectSttModelFromFileList(Files(dir, kTransducerFiles), dir, "auto");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SttModelKind::kTransducer) << r.error;
}

TEST(DetectParentPathHints, ParentSenseFolderDoesNotForceSenseVoice) {
  const std::string dir = "/models/sense-archive/generic-ctc";
  const auto r = sherpaonnx::DetectSttModelFromFileList(
      Files(dir, {"model.onnx", "tokens.txt"}), dir, "auto");
  EXPECT_NE(r.selectedKind, sherpaonnx::SttModelKind::kSenseVoice);
}

TEST(DetectParentPathHints, ParentNemoFolderDoesNotForceNemoTransducer) {
  const std::string dir = "/models/nemo-models/icefall-zipformer";
  const auto r = sherpaonnx::DetectSttModelFromFileList(Files(dir, kTransducerFiles), dir, "auto");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SttModelKind::kTransducer) << r.error;
  EXPECT_NE(r.selectedKind, sherpaonnx::SttModelKind::kNemoTransducer);
}

TEST(DetectParentPathHints, ParentCannFolderIsNotHardwareSpecific) {
  const std::string dir = "/models/cann-sdk/onnx-zipformer";
  // No ONNX files, so no kind resolves and the hardware flag is what the caller sees.
  const auto r = sherpaonnx::DetectSttModelFromFileList(
      Files(dir, {"weights.bin", "tokens.txt"}), dir, "auto");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SttModelKind::kUnknown);
  EXPECT_FALSE(r.isHardwareSpecificUnsupported);
}

TEST(DetectParentPathHints, HardwareSpecificFromFolderOrFileNames) {
  {
    const std::string dir = "/models/zipformer-rk3588-int8";
    const auto r = sherpaonnx::DetectSttModelFromFileList(Files(dir, {"weights.bin", "tokens.txt"}), dir, "auto");
    EXPECT_TRUE(r.isHardwareSpecificUnsupported);
  }
  {
    const std::string dir = "/models/some-pack";
    const auto r = sherpaonnx::DetectSttModelFromFileList(
        Files(dir, {"encoder.rknn", "tokens.txt"}), dir, "auto");
    EXPECT_TRUE(r.isHardwareSpecificUnsupported);
  }
  {
    const std::string dir = "/models/some-pack";
    const auto r = sherpaonnx::DetectSttModelFromFileList(
        Files(dir, {"model.om", "tokens.txt"}), dir, "auto");
    EXPECT_TRUE(r.isHardwareSpecificUnsupported);
  }
}

TEST(DetectParentPathHints, ParentKokoroFolderDoesNotDecideKittenPack) {
  const std::string dir = "/models/kokoro-cache/kitten-tts-nano";
  const auto r = sherpaonnx::DetectTtsModelFromFileList(
      Files(dir, {"model.onnx", "voices.bin", "tokens.txt"}), dir, "auto");
  EXPECT_EQ(r.selectedKind, sherpaonnx::TtsModelKind::kKitten) << r.error;
  for (const auto& m : r.detectedModels) {
    EXPECT_NE(m.type, "kokoro") << "parent folder name leaked into the kokoro hint";
  }
}

TEST(DetectParentPathHints, LeafNameIgnoresTrailingSeparators) {
  using sherpaonnx::model_detect::DirLeafName;
  EXPECT_EQ(DirLeafName("/models/vad-cache/my-pack"), "my-pack");
  EXPECT_EQ(DirLeafName("/models/vad-cache/my-pack/"), "my-pack");
  EXPECT_EQ(DirLeafName("/models/vad-cache/my-pack//"), "my-pack");
  EXPECT_EQ(DirLeafName("my-pack"), "my-pack");
  EXPECT_EQ(DirLeafName("m/sherpa-onnx-asset.tar.bz2"), "sherpa-onnx-asset.tar.bz2");
}

TEST(DetectParentPathHints, TrailingSlashModelDirStillUsesLeafName) {
  const std::string dir = "/models/nemo-models/icefall-zipformer/";
  const auto r = sherpaonnx::DetectSttModelFromFileList(Files(dir, kTransducerFiles), dir, "auto");
  EXPECT_EQ(r.selectedKind, sherpaonnx::SttModelKind::kTransducer) << r.error;
}
