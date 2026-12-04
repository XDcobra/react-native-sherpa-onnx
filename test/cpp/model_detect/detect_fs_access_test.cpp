// Detection on a folder the process cannot stat must report an error, never throw.
// A std::filesystem call without an error_code raises filesystem_error for EACCES,
// which on a JNI thread aborts the app.
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-detect.h"

namespace fs = std::filesystem;
using namespace sherpaonnx;

namespace {

// Folder "locked/model" where "locked" has no access bits: stat on the child fails with EACCES.
class LockedParent : public ::testing::Test {
 protected:
  void SetUp() override {
    if (geteuid() == 0) GTEST_SKIP() << "root ignores directory permissions";
    const char* tmp = std::getenv("TMPDIR");
    root_ = fs::path(tmp ? tmp : "/tmp") / ("detect_fs_access_" + std::to_string(getpid()));
    fs::create_directories(root_ / "locked" / "model");
    std::ofstream(root_ / "locked" / "model" / "model.onnx") << "x";
    chmod((root_ / "locked").c_str(), 0);
    modelDir_ = (root_ / "locked" / "model").string();
  }
  void TearDown() override {
    if (root_.empty()) return;
    chmod((root_ / "locked").c_str(), 0700);
    std::error_code ec;
    fs::remove_all(root_, ec);
  }
  fs::path root_;
  std::string modelDir_;
};

}  // namespace

TEST_F(LockedParent, HelpersDoNotThrow) {
  EXPECT_NO_THROW({
    EXPECT_FALSE(model_detect::FileExists(modelDir_));
    EXPECT_FALSE(model_detect::IsDirectory(modelDir_));
    EXPECT_TRUE(model_detect::ListFiles(modelDir_).empty());
    EXPECT_TRUE(model_detect::ListDirectories(modelDir_).empty());
    EXPECT_TRUE(model_detect::ListFilesRecursive(modelDir_, 4).empty());
  });
  EXPECT_EQ(model_detect::AccessDeniedHint(modelDir_), " (permission denied)");
}

TEST_F(LockedParent, DetectTtsReportsError) {
  TtsDetectResult result;
  EXPECT_NO_THROW(result = DetectTtsModel(modelDir_, std::nullopt, "auto", std::string()));
  EXPECT_FALSE(result.ok);
  EXPECT_NE(result.error.find("permission denied"), std::string::npos) << result.error;
}

TEST_F(LockedParent, DetectSttReportsError) {
  SttDetectResult result;
  EXPECT_NO_THROW(result = DetectSttModel(modelDir_, std::nullopt, "auto", std::string(), false));
  EXPECT_FALSE(result.ok);
  EXPECT_NE(result.error.find("permission denied"), std::string::npos) << result.error;
}

TEST(DetectFsAccess, MissingFolderHasNoPermissionHint) {
  EXPECT_EQ(model_detect::AccessDeniedHint("/nonexistent/sherpa/model"), "");
}
