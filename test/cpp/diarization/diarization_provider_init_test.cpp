// The init attempt list of the SDK's own diarization sessions (Sortformer, pyannote
// segmentation): out of memory ends the list and keeps the module's code; a provider no engine
// knows is an unavailable attempt, never cpu. The OOM injection point sits inside the ladder's
// build step, so this is the path a real std::bad_alloc from session creation takes.

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "diarization-types.h"
#include "ort/ApplyOrtProvider.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"
#include "pyannote-segmentation-model.h"
#include "sortformer-streaming-model.h"

namespace sherpaonnx::diarization {
namespace {

struct ScopedOomInjection {
  explicit ScopedOomInjection(const char* spec) { SetOomInjectionOverride(spec); }
  ~ScopedOomInjection() { SetOomInjectionOverride(nullptr); }
};

size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}

TEST(DiarizationProviderInit, SortformerOutOfMemoryEndsTheListAndKeepsItsCode) {
  ScopedOomInjection injection("diarization:init");
  SortformerStreamingModel model;
  StreamingDiarizerConfig config;
  config.model_path = "/nonexistent/sortformer.onnx";
  config.provider = "cpu\ncpu";
  const Status st = model.Initialize(config);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrOutOfMemory) << st.message;
  const std::string report = model.ProviderReport();
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

TEST(DiarizationProviderInit, PyannoteOutOfMemoryEndsTheListAndKeepsItsCode) {
  ScopedOomInjection injection("diarization:init");
  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "/nonexistent/segmentation.onnx";
  options.provider = "cpu\ncpu";
  const Status st = model.Load(options);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrOutOfMemory) << st.message;
  const std::string report = model.providerResult().ReportJson();
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

TEST(DiarizationProviderInit, AnUnknownProviderIsAProviderFailureWithoutACpuAttempt) {
  SortformerStreamingModel model;
  StreamingDiarizerConfig config;
  config.model_path = "/nonexistent/sortformer.onnx";
  config.provider = "no-such-provider";
  const Status st = model.Initialize(config);
  EXPECT_FALSE(st.ok);
  // Every attempt unavailable: the provider is the problem, never a model-load error (N9).
  EXPECT_EQ(st.code, kErrProviderFailed) << st.message;
  const std::string report = model.ProviderReport();
  EXPECT_NE(report.find("\"kind\":\"provider_failed\""), std::string::npos) << report;
  EXPECT_NE(report.find("\"reason\":\"unknown_provider\""), std::string::npos) << report;
  EXPECT_EQ(Count(report, "\"outcome\""), 1u) << report;
}

TEST(DiarizationProviderInit, PyannoteWithOnlyUnavailableAttemptsIsAProviderFailure) {
  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "/nonexistent/segmentation.onnx";
  options.provider = "no-such-provider";
  const Status st = model.Load(options);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrProviderFailed) << st.message;
  EXPECT_NE(model.providerResult().ReportJson().find("\"kind\":\"provider_failed\""),
            std::string::npos);
}

TEST(DiarizationProviderInit, AFailingCpuModelStaysAModelError) {
  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "/nonexistent/segmentation.onnx";
  options.provider = "cpu";
  const Status st = model.Load(options);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.code, kErrProviderFailed);
}

// ---- the SDK's own sessions: the pre-check and the entry handed to the session -------------

// Runs the real pyannote load path with the android-21 sherpa-onnx prebuilt facts (sherpa
// engines cannot use nnapi there) and records what reached the session options.
class PyannoteOwnSessionProviderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    sherpa_onnx::SetSherpaBuildFactsForTesting(sherpa_onnx::SherpaBuildFacts{});
    sherpa_onnx::SetOrtProviderApplyObserverForTesting(
        [this](const sherpa_onnx::OrtProviderAttempt& a) { applied_.push_back(a); });
    dir_ = std::filesystem::temp_directory_path() / "sherpa-onnx-pyannote-provider-test";
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override {
    sherpa_onnx::SetOrtProviderApplyObserverForTesting({});
    sherpa_onnx::ClearSherpaBuildFactsForTesting();
    sherpa_onnx::ClearHostFactsForTesting();
    sherpa_onnx::ClearOrtAvailableProvidersForTesting();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  std::string WriteConfig(const std::string& content) {
    const std::string path = (dir_ / "provider.config").string();
    std::ofstream(path) << content;
    return path;
  }
  std::vector<sherpa_onnx::OrtProviderAttempt> applied_;
  std::filesystem::path dir_;
};

TEST_F(PyannoteOwnSessionProviderTest, NnapiIsTriedWithItsFlagsWhateverTheSherpaBuild) {
  sherpa_onnx::HostFacts android;
  android.platform = sherpa_onnx::HostPlatform::kAndroid;
  android.android_api = 33;
  sherpa_onnx::SetHostFactsForTesting(android);
  sherpa_onnx::SetOrtAvailableProvidersForTesting({"NnapiExecutionProvider", "CPUExecutionProvider"});
  const std::string file = WriteConfig("NNAPI_FLAG_USE_FP16=1\nNNAPI_FLAG_CPU_DISABLED=1\n");

  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "test/fixtures/alignment/relu_smoke.onnx";
  options.provider = "nnapi:" + file;
  (void)model.Load(options);
  const std::string report = model.providerResult().ReportJson();

  // Built, not refused by the sherpa-onnx build facts (the host has no NNAPI, so it fails there).
  EXPECT_EQ(report.find("not_compiled"), std::string::npos) << report;
  EXPECT_NE(report.find("\"reason\":\"create_failed\""), std::string::npos) << report;
  ASSERT_EQ(applied_.size(), 1u);
  EXPECT_EQ(applied_[0].provider, "nnapi");
  EXPECT_EQ(applied_[0].config_file, file);
  EXPECT_EQ(applied_[0].ep_options.at("NNAPI_FLAG_USE_FP16"), "1");
  EXPECT_EQ(applied_[0].ep_options.at("NNAPI_FLAG_CPU_DISABLED"), "1");
}

TEST_F(PyannoteOwnSessionProviderTest, CoreMlKeysOfTheFileReachTheSession) {
  const std::string file =
      WriteConfig("ModelFormat=MLProgram\nModelCacheDirectory=" + (dir_ / "cache").string() +
                  "\nLogSeverityLevel=3\n");
  PyannoteSegmentationModel model;
  PyannoteLoadOptions options;
  options.model_path = "test/fixtures/alignment/relu_smoke.onnx";
  options.provider = "coreml:" + file;
  (void)model.Load(options);
  const std::string report = model.providerResult().ReportJson();

  ASSERT_EQ(applied_.size(), 1u) << report;
  EXPECT_EQ(applied_[0].provider, "coreml");
  EXPECT_EQ(applied_[0].Describe(), "CoreML (ModelFormat=MLProgram)");
  EXPECT_EQ(applied_[0].ep_options.at("ModelCacheDirectory"), (dir_ / "cache").string());
  EXPECT_EQ(applied_[0].session_keys.at("LogSeverityLevel"), "3");
}

}  // namespace
}  // namespace sherpaonnx::diarization
