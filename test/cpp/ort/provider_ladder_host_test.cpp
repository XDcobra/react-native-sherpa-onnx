// Execution-provider configuration and the init fallback: the CoreML option
// map, the compiled-model cache fingerprint, the ladder steps (with a failure
// forced at every step), the cache summary and the Core ML session probe.

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"

namespace fs = std::filesystem;
using namespace sherpa_onnx;

namespace {

class TempDir {
 public:
  TempDir() {
    static int n = 0;
    path_ = (fs::temp_directory_path() /
             ("sherpa-onnx-ladder-test-" + std::to_string(::getpid()) + "-" + std::to_string(n++)))
                .string();
    fs::remove_all(path_);
    fs::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const std::string& path() const { return path_; }
  std::string Write(const std::string& name, const std::string& content) const {
    const std::string p = path_ + "/" + name;
    fs::create_directories(fs::path(p).parent_path());
    std::ofstream(p, std::ios::binary) << content;
    return p;
  }

 private:
  std::string path_;
};

// Restores the process-wide CoreML settings after each test.
class ProviderLadderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetCoreMlCacheRoot("");
    SetCoreMlOsVersionForTesting(17, 0);
    // The plan keeps only providers ONNX Runtime lists (the host build lacks XNNPACK / NNAPI).
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "CPUExecutionProvider"});
  }
  void TearDown() override {
    SetCoreMlCacheRoot("");
    SetCoreMlOsVersionForTesting(0, 0);
    ClearOrtAvailableProvidersForTesting();
  }
};

std::vector<std::string> Steps(std::string_view provider, const std::vector<std::string>& paths = {}) {
  std::vector<std::string> out;
  for (const auto& a : PlanOrtProviderAttempts(provider, paths)) out.push_back(a.Describe());
  return out;
}

std::string ReadAll(const std::string& path) {
  std::ifstream is(path);
  return std::string(std::istreambuf_iterator<char>(is), {});
}

}  // namespace

// ---- steps per requested provider -------------------------------------------

TEST_F(ProviderLadderTest, StepsPerProvider) {
  EXPECT_EQ(Steps("cpu"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(Steps(""), (std::vector<std::string>{""}));
  EXPECT_EQ(Steps("xnnpack"), (std::vector<std::string>{"xnnpack", "cpu"}));
  EXPECT_EQ(Steps("nnapi"), (std::vector<std::string>{"nnapi", "cpu"}));
  // QNN needs its own artifacts; a cpu step could not load them.
  EXPECT_EQ(Steps("qnn"), (std::vector<std::string>{"qnn"}));
#if defined(__APPLE__)
  EXPECT_EQ(Steps("coreml"),
            (std::vector<std::string>{"CoreML (ModelFormat=MLProgram)",
                                      "CoreML (ModelFormat=NeuralNetwork)", "cpu"}));
  EXPECT_EQ(Steps("CoreML"), Steps("coreml"));
#endif
}

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, BelowIos17StartsWithNeuralNetwork) {
  // On iOS 16 Core ML aborts the process while loading some ML Programs.
  for (int major : {15, 16}) {
    SetCoreMlOsVersionForTesting(major, 0);
    EXPECT_EQ(Steps("coreml"),
              (std::vector<std::string>{"CoreML (ModelFormat=NeuralNetwork)", "cpu"}))
        << major;
  }
  SetCoreMlOsVersionForTesting(17, 0);
  EXPECT_EQ(Steps("coreml").front(), "CoreML (ModelFormat=MLProgram)");
}

TEST_F(ProviderLadderTest, CallerMlProgramWinsBelowIos17) {
  TempDir dir;
  const std::string file = dir.Write("p.config", "ModelFormat=MLProgram\n");
  SetCoreMlOsVersionForTesting(16, 0);
  EXPECT_EQ(Steps("coreml:" + file),
            (std::vector<std::string>{"CoreML (ModelFormat=MLProgram)",
                                      "CoreML (ModelFormat=NeuralNetwork)", "cpu"}));
}

TEST_F(ProviderLadderTest, MlProgramNeedsIos15) {
  SetCoreMlOsVersionForTesting(14, 8);
  EXPECT_EQ(Steps("coreml"),
            (std::vector<std::string>{"CoreML (ModelFormat=NeuralNetwork)", "cpu"}));
}

TEST_F(ProviderLadderTest, CallerFileKeysWinAndNeuralNetworkSkipsMlProgram) {
  TempDir dir;
  const std::string file = dir.Write("p.config",
                                     "# comment\nModelFormat = NeuralNetwork\nMLComputeUnits=CPUOnly\n"
                                     "LogSeverityLevel=1\nSessionConfig.x.y=1\n");
  const auto attempts = PlanOrtProviderAttempts("coreml:" + file, {});
  ASSERT_EQ(attempts.size(), 2u);
  EXPECT_EQ(attempts[0].coreml_options.at(kCoreMlModelFormat), "NeuralNetwork");
  EXPECT_EQ(attempts[0].coreml_options.at(kCoreMlComputeUnits), "CPUOnly");
  EXPECT_EQ(attempts[0].coreml_options.count("LogSeverityLevel"), 0u);
  EXPECT_EQ(attempts[0].session_keys.at("LogSeverityLevel"), "1");
  EXPECT_EQ(attempts[0].session_keys.at("SessionConfig.x.y"), "1");
  EXPECT_EQ(attempts[1].provider, "cpu");
  EXPECT_EQ(attempts[1].session_keys.at("LogSeverityLevel"), "1");
}

TEST_F(ProviderLadderTest, MissingCallerFileFallsBackToCpu) {
  EXPECT_EQ(Steps("coreml:/no/such/provider.config"), (std::vector<std::string>{"cpu"}));
}

TEST_F(ProviderLadderTest, CpuAndNeuralEngineNeedsIos16) {
  TempDir dir;
  const std::string file = dir.Write("p.config", "MLComputeUnits=CPUAndNeuralEngine\n");
  SetCoreMlOsVersionForTesting(15, 4);
  EXPECT_EQ(PlanOrtProviderAttempts("coreml:" + file, {}).front().coreml_options.at(kCoreMlComputeUnits),
            "ALL");
  SetCoreMlOsVersionForTesting(16, 0);
  EXPECT_EQ(PlanOrtProviderAttempts("coreml:" + file, {}).front().coreml_options.at(kCoreMlComputeUnits),
            "CPUAndNeuralEngine");
}

TEST_F(ProviderLadderTest, DefaultsAreAllComputeUnits) {
  const auto a = PlanOrtProviderAttempts("coreml", {}).front();
  EXPECT_EQ(a.coreml_options.at(kCoreMlComputeUnits), "ALL");
  EXPECT_EQ(a.coreml_options.count(kCoreMlCacheDirectory), 0u);  // no cache root
}
#endif

// ---- cache directory and fingerprint ----------------------------------------

TEST_F(ProviderLadderTest, CollectModelFilesExpandsDirectories) {
  TempDir dir;
  dir.Write("m/encoder.onnx", "a");
  dir.Write("m/decoder.onnx", "b");
  dir.Write("m/tokens.txt", "c");
  dir.Write("m/sub/joiner.onnx", "d");
  dir.Write("m/sub/deeper/x/no.onnx", "e");
  const auto files = CollectModelFiles({dir.path() + "/m", dir.path() + "/m/tokens.txt", "/no/such"});
  EXPECT_EQ(files.size(), 4u);
  EXPECT_NE(std::find(files.begin(), files.end(), dir.path() + "/m/sub/joiner.onnx"), files.end());
  EXPECT_NE(std::find(files.begin(), files.end(), dir.path() + "/m/tokens.txt"), files.end());
}

TEST_F(ProviderLadderTest, FingerprintCoversFilesOptionsAndOrtVersion) {
  TempDir dir;
  const std::string a = dir.Write("a/model.onnx", "same-bytes");
  const std::string b = dir.Write("b/model.onnx", "same-bytes");
  const OrtOptionMap opts = {{kCoreMlModelFormat, "MLProgram"}, {kCoreMlComputeUnits, "ALL"}};
  const std::string fa = CoreMlFingerprint({a}, opts, "1.28.2");
  EXPECT_EQ(fa, CoreMlFingerprint({a}, opts, "1.28.2"));
  EXPECT_EQ(fa.size(), 16u);
  // Two models with the same graph (same size, same names) in different places get
  // different directories: ONNX Runtime keys an in-memory model by its names only.
  EXPECT_NE(fa, CoreMlFingerprint({b}, opts, "1.28.2"));
  EXPECT_NE(fa, CoreMlFingerprint({a}, opts, "1.29.0"));
  OrtOptionMap nn = opts;
  nn[kCoreMlModelFormat] = "NeuralNetwork";
  EXPECT_NE(fa, CoreMlFingerprint({a}, nn, "1.28.2"));
  // The cache directory itself is not part of the key.
  OrtOptionMap with_dir = opts;
  with_dir[kCoreMlCacheDirectory] = "/x";
  EXPECT_EQ(fa, CoreMlFingerprint({a}, with_dir, "1.28.2"));
  // A model replaced in place (new size) gets a new directory.
  dir.Write("a/model.onnx", "other-bytes!");
  EXPECT_NE(fa, CoreMlFingerprint({a}, opts, "1.28.2"));
}

TEST_F(ProviderLadderTest, MtimeChangesTheFingerprint) {
  TempDir dir;
  const std::string a = dir.Write("model.onnx", "x");
  const OrtOptionMap opts = {{kCoreMlModelFormat, "MLProgram"}};
  const std::string before = CoreMlFingerprint({a}, opts, "v");
  fs::last_write_time(a, fs::last_write_time(a) + std::chrono::seconds(5));
  EXPECT_NE(before, CoreMlFingerprint({a}, opts, "v"));
}

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, CacheDirectoryUnderTheRootPerModelSet) {
  TempDir root;
  TempDir models;
  const std::string m = models.Write("m/model.onnx", "x");
  SetCoreMlCacheRoot(root.path());
  const auto steps = PlanProviderSteps("coreml", {models.path() + "/m"});
  ASSERT_EQ(steps.size(), 3u);
  ASSERT_FALSE(steps[0].cache_dir.empty());
  EXPECT_EQ(fs::path(steps[0].cache_dir).parent_path().string(), root.path());
  EXPECT_TRUE(fs::is_directory(steps[0].cache_dir));
  // MLProgram and NeuralNetwork compile into different directories.
  EXPECT_NE(steps[0].cache_dir, steps[1].cache_dir);
  EXPECT_TRUE(steps[2].cache_dir.empty());
  EXPECT_EQ(steps[2].engine_provider, "cpu");
  // The engine gets sherpa-onnx's `coreml:<config file>` with the whole map.
  ASSERT_EQ(steps[0].engine_provider.rfind("coreml:", 0), 0u);
  const std::string text = ReadAll(steps[0].engine_provider.substr(7));
  EXPECT_NE(text.find("ModelFormat=MLProgram\n"), std::string::npos) << text;
  EXPECT_NE(text.find("MLComputeUnits=ALL\n"), std::string::npos) << text;
  EXPECT_NE(text.find("ModelCacheDirectory=" + steps[0].cache_dir + "\n"), std::string::npos) << text;
  // The SDK's own sessions read the same file back unchanged.
  const auto again = PlanOrtProviderAttempts(steps[0].engine_provider, {m});
  EXPECT_EQ(again.front().coreml_options.at(kCoreMlCacheDirectory), steps[0].cache_dir);
  EXPECT_EQ(again.front().coreml_options.at(kCoreMlModelFormat), "MLProgram");
}
#endif

TEST_F(ProviderLadderTest, CacheSummaryCountsCompiledPartitionsPerFormat) {
  TempDir dir;
  dir.Write("k1/0_dynamic_mlprogram/model/compiled_model.mlmodelc/x", "");
  dir.Write("k1/1_dynamic_mlprogram/model/Manifest.json", "");  // never compiled
  dir.Write("k2/0_static_nn/compiled_model.mlmodelc/x", "");
  dir.Write("k2/model.txt", "");
  dir.Write("provider-0.config", "");
  const CoreMlCacheSummary s = SummarizeCoreMlCache(dir.path());
  EXPECT_EQ(s.sessions, 2);
  EXPECT_EQ(s.ml_program, 1);
  EXPECT_EQ(s.ml_program_failed, 1);
  EXPECT_EQ(s.neural_network, 1);
  EXPECT_EQ(SummarizeCoreMlCache("/no/such").sessions, 0);
}

TEST_F(ProviderLadderTest, ReportsTheProviderOfTheStepThatWon) {
  // Whatever the cache holds: a sherpa-onnx build without the Core ML options writes nothing there.
  TempDir dir;
  ProviderStep step;
  step.attempt.provider = "coreml";
  step.attempt.coreml_options[kCoreMlModelFormat] = "MLProgram";
  step.cache_dir = dir.path();
  EXPECT_EQ(ReportedProvider(step, "test"), "coreml");
  dir.Write("k/0_dynamic_mlprogram/model/compiled_model.mlmodelc/x", "");
  EXPECT_EQ(ReportedProvider(step, "test"), "coreml");
  step.attempt.provider = "cpu";
  EXPECT_EQ(ReportedProvider(step, "test"), "cpu");
}

// ---- the ladder, a failure forced at each step ------------------------------

namespace {

struct Recorder {
  std::vector<std::string> built;
  std::vector<std::string> warmed;
  int teardowns = 0;
  std::vector<std::string> failCreate;
  std::vector<std::string> failWarmup;
  bool live = false;

  static std::string Name(const ProviderStep& s) { return s.attempt.Describe(); }
  bool Has(const std::vector<std::string>& v, const std::string& n) const {
    return std::find(v.begin(), v.end(), n) != v.end();
  }
  ProviderLadderResult Run(std::string_view provider, const std::vector<std::string>& paths = {}) {
    std::string current;
    return RunProviderLadder(
        provider, paths, "test",
        [&](const ProviderStep& step, std::string* error) {
          current = Name(step);
          built.push_back(current);
          if (Has(failCreate, current)) {
            if (current == "cpu") throw std::runtime_error("create threw at " + current);
            *error = "create failed at " + current;
            return false;
          }
          live = true;
          return true;
        },
        [&](std::string* error) {
          warmed.push_back(current);
          if (Has(failWarmup, current)) {
            *error = "warm-up failed at " + current;
            return false;
          }
          return true;
        },
        [&]() {
          ++teardowns;
          live = false;
        });
  }
};

const char* kMlp = "CoreML (ModelFormat=MLProgram)";
const char* kNn = "CoreML (ModelFormat=NeuralNetwork)";

}  // namespace

TEST_F(ProviderLadderTest, ProviderOrtLacksPlansCpu) {
  // sherpa-onnx and the SDK's own sessions run such a request on cpu; the plan
  // says so, so the engine reports cpu and spends no warm-up.
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  EXPECT_EQ(Steps("xnnpack"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(Steps("nnapi"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(Steps("coreml"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(Steps("cuda"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(Steps("no-such-provider"), (std::vector<std::string>{"cpu"}));
  // qnn stays as requested (sherpa-onnx decides); cpu stays cpu.
  EXPECT_EQ(Steps("qnn"), (std::vector<std::string>{"qnn"}));
  EXPECT_EQ(Steps("cpu"), (std::vector<std::string>{"cpu"}));
  Recorder r;
  r.failWarmup = {"cpu"};
  const auto res = r.Run("xnnpack");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"cpu"}));
  EXPECT_TRUE(r.warmed.empty());
  // An unknown provider list changes nothing.
  SetOrtAvailableProvidersForTesting({});
  EXPECT_EQ(Steps("xnnpack"), (std::vector<std::string>{"xnnpack", "cpu"}));
}

TEST_F(ProviderLadderTest, CpuBuildsOnceWithoutWarmUp) {
  Recorder r;
  const auto res = r.Run("cpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"cpu"}));
  EXPECT_TRUE(r.warmed.empty());
}

TEST_F(ProviderLadderTest, CpuCreateFailureRejectsWithItsError) {
  Recorder r;
  r.failCreate = {"cpu"};
  const auto res = r.Run("cpu");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(res.error, "create threw at cpu");
}

TEST_F(ProviderLadderTest, XnnpackWarmUpFailureFallsBackToCpu) {
  Recorder r;
  r.failWarmup = {"xnnpack"};
  const auto res = r.Run("xnnpack");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"xnnpack", "cpu"}));
  EXPECT_EQ(r.warmed, (std::vector<std::string>{"xnnpack"}));  // never on the last step
  EXPECT_EQ(r.teardowns, 1);
  ASSERT_EQ(res.fallbacks.size(), 1u);
  EXPECT_EQ(res.fallbacks[0], "xnnpack warm-up: warm-up failed at xnnpack");
}

TEST_F(ProviderLadderTest, XnnpackWorks) {
  Recorder r;
  const auto res = r.Run("xnnpack");
  EXPECT_EQ(res.execution_provider, "xnnpack");
  EXPECT_EQ(r.warmed, (std::vector<std::string>{"xnnpack"}));
}

TEST_F(ProviderLadderTest, QnnHasNoFallback) {
  Recorder r;
  r.failCreate = {"qnn"};
  const auto res = r.Run("qnn");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(r.built, (std::vector<std::string>{"qnn"}));
  EXPECT_TRUE(r.warmed.empty());
}

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, CoreMlMlProgramWins) {
  Recorder r;
  const auto res = r.Run("coreml");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "coreml");
  EXPECT_EQ(res.step, kMlp);
  EXPECT_EQ(r.built, (std::vector<std::string>{kMlp}));
  EXPECT_EQ(r.warmed, (std::vector<std::string>{kMlp}));
}

TEST_F(ProviderLadderTest, CoreMlCreateFailureAtMlProgram) {
  Recorder r;
  r.failCreate = {kMlp};
  const auto res = r.Run("coreml");
  EXPECT_EQ(res.execution_provider, "coreml");
  EXPECT_EQ(res.step, kNn);
  EXPECT_EQ(r.built, (std::vector<std::string>{kMlp, kNn}));
  EXPECT_EQ(r.teardowns, 0);
}

TEST_F(ProviderLadderTest, CoreMlWarmUpFailureAtMlProgram) {
  Recorder r;
  r.failWarmup = {kMlp};
  const auto res = r.Run("coreml");
  EXPECT_EQ(res.step, kNn);
  EXPECT_EQ(r.teardowns, 1);
  EXPECT_TRUE(r.live);
}

TEST_F(ProviderLadderTest, CoreMlFailsAtBothFormatsLandsOnCpu) {
  for (int variant = 0; variant < 4; ++variant) {
    Recorder r;
    // create / warm-up failures in every combination of the two CoreML steps
    (variant & 1 ? r.failCreate : r.failWarmup).push_back(kMlp);
    (variant & 2 ? r.failCreate : r.failWarmup).push_back(kNn);
    const auto res = r.Run("coreml");
    EXPECT_TRUE(res.ok) << variant;
    EXPECT_EQ(res.execution_provider, "cpu") << variant;
    EXPECT_EQ(r.built, (std::vector<std::string>{kMlp, kNn, "cpu"})) << variant;
    EXPECT_EQ(res.fallbacks.size(), 2u) << variant;
    EXPECT_TRUE(r.live) << variant;
  }
}

TEST_F(ProviderLadderTest, CoreMlEveryStepFailsRejectsWithTheCpuError) {
  Recorder r;
  r.failCreate = {kMlp, kNn, "cpu"};
  const auto res = r.Run("coreml");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(res.error, "create threw at cpu");
  EXPECT_EQ(res.fallbacks.size(), 3u);
}

TEST_F(ProviderLadderTest, CoreMlRejectedOptionsSkipTheStepWithoutBuilding) {
  TempDir dir;
  const std::string file = dir.Write("p.config", "NoSuchCoreMLOption=1\n");
  Recorder r;
  const auto res = r.Run("coreml:" + file);
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"cpu"}));
  ASSERT_EQ(res.fallbacks.size(), 2u);
  EXPECT_NE(res.fallbacks[0].find("NoSuchCoreMLOption"), std::string::npos) << res.fallbacks[0];
}
#endif


// ---- failure markers --------------------------------------------------------

#if defined(__APPLE__)
namespace {

struct MarkerFixture {
  TempDir root;
  TempDir models;
  std::string model;
  MarkerFixture() {
    model = models.Write("m/model.onnx", "bytes");
    SetCoreMlCacheRoot(root.path());
  }
  std::vector<std::string> Paths() const { return {models.path() + "/m"}; }
  std::string MarkerOfFirstStep(std::string_view provider = "coreml") const {
    return StepFailureMarkerPath(PlanProviderSteps(provider, Paths()).front());
  }
};

}  // namespace

TEST_F(ProviderLadderTest, FailedStepWritesAMarkerAndLaterInitsSkipIt) {
  MarkerFixture f;
  Recorder first;
  first.failCreate = {kMlp};
  ASSERT_TRUE(first.Run("coreml", f.Paths()).ok);
  EXPECT_EQ(first.built, (std::vector<std::string>{kMlp, kNn}));
  ASSERT_TRUE(fs::exists(f.MarkerOfFirstStep()));
  const std::string text = ReadAll(f.MarkerOfFirstStep());
  EXPECT_NE(text.find("os=" + CoreMlOsIdentity()), std::string::npos) << text;
  EXPECT_NE(text.find("phase=create"), std::string::npos) << text;

  Recorder second;  // MLProgram would work now, but the marker skips it
  const auto res = second.Run("coreml", f.Paths());
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.skipped, 1);
  EXPECT_EQ(second.built, (std::vector<std::string>{kNn}));
  EXPECT_EQ(res.step, kNn);
}

TEST_F(ProviderLadderTest, WarmUpFailureWritesAMarkerToo) {
  MarkerFixture f;
  Recorder r;
  r.failWarmup = {kMlp, kNn};
  const auto res = r.Run("coreml", f.Paths());
  EXPECT_EQ(res.execution_provider, "cpu");
  const auto steps = PlanProviderSteps("coreml", f.Paths());
  EXPECT_NE(ReadAll(StepFailureMarkerPath(steps[0])).find("phase=warm-up"), std::string::npos);
  EXPECT_TRUE(fs::exists(StepFailureMarkerPath(steps[1])));
  Recorder again;
  EXPECT_EQ(again.Run("coreml", f.Paths()).skipped, 2);
  EXPECT_EQ(again.built, (std::vector<std::string>{"cpu"}));
}

TEST_F(ProviderLadderTest, IncompleteMarkerIsIgnoredAndKept) {
  // A marker another init is writing (or an old one without the identity lines)
  // is no reason to skip the step and none to delete it.
  MarkerFixture f;
  const auto steps = PlanProviderSteps("coreml", f.Paths());
  const std::string marker = StepFailureMarkerPath(steps[0]);
  ASSERT_FALSE(marker.empty());
  std::ofstream(marker) << "# A CoreML step that failed at init\nstep=x\n";
  std::string reason;
  EXPECT_FALSE(ReadStepFailureMarker(steps[0], &reason));
  EXPECT_TRUE(fs::exists(marker));
  std::ofstream(marker, std::ios::trunc) << "os=" << CoreMlOsIdentity() << "\n";
  EXPECT_FALSE(ReadStepFailureMarker(steps[0], &reason));
  EXPECT_TRUE(fs::exists(marker));
}

TEST_F(ProviderLadderTest, MarkerIsWrittenWholeWithNoTempFileLeft) {
  MarkerFixture f;
  Recorder r;
  r.failCreate = {kMlp};
  ASSERT_TRUE(r.Run("coreml", f.Paths()).ok);
  const std::string marker = f.MarkerOfFirstStep();
  const std::string text = ReadAll(marker);
  EXPECT_NE(text.find("error="), std::string::npos) << text;
  for (const auto& entry : fs::directory_iterator(fs::path(marker).parent_path())) {
    EXPECT_EQ(entry.path().filename().string().find(".tmp"), std::string::npos)
        << entry.path();
  }
}

TEST_F(ProviderLadderTest, NoMarkerWhenEveryStepFails) {
  MarkerFixture f;
  Recorder r;
  r.failCreate = {kMlp, kNn, "cpu"};
  EXPECT_FALSE(r.Run("coreml", f.Paths()).ok);
  EXPECT_FALSE(fs::exists(f.MarkerOfFirstStep()));
}

TEST_F(ProviderLadderTest, AnotherOsBuildRetriesTheStep) {
  MarkerFixture f;
  Recorder first;
  first.failCreate = {kMlp};
  first.Run("coreml", f.Paths());
  SetCoreMlOsVersionForTesting(17, 0, "other-build");
  Recorder second;
  second.Run("coreml", f.Paths());
  EXPECT_EQ(second.built, (std::vector<std::string>{kMlp}));
  EXPECT_FALSE(fs::exists(f.MarkerOfFirstStep()));  // stale marker removed, MLProgram won
  SetCoreMlOsVersionForTesting(17, 1);
  Recorder third;
  third.Run("coreml", f.Paths());
  EXPECT_EQ(third.built, (std::vector<std::string>{kMlp}));
}

TEST_F(ProviderLadderTest, AnotherSherpaOnnxBuildRetriesTheStep) {
  MarkerFixture f;
  SetCoreMlRuntimeIdentity("2.0.1 aaaa");
  Recorder first;
  first.failCreate = {kMlp};
  first.Run("coreml", f.Paths());
  EXPECT_NE(ReadAll(f.MarkerOfFirstStep()).find("sherpa-onnx=2.0.1 aaaa"), std::string::npos);
  SetCoreMlRuntimeIdentity("2.0.1 bbbb");
  Recorder second;
  second.Run("coreml", f.Paths());
  EXPECT_EQ(second.built, (std::vector<std::string>{kMlp}));
  SetCoreMlRuntimeIdentity("");
}

TEST_F(ProviderLadderTest, AnotherOrtVersionOrOptionUsesAnotherCacheDirectory) {
  MarkerFixture f;
  Recorder first;
  first.failCreate = {kMlp};
  first.Run("coreml", f.Paths());
  // Options are part of the fingerprint (the ORT version is too: see FingerprintCovers...).
  TempDir cfg;
  const std::string file = cfg.Write("p.config", "MLComputeUnits=CPUOnly\n");
  EXPECT_NE(PlanProviderSteps("coreml:" + file, f.Paths()).front().cache_dir,
            PlanProviderSteps("coreml", f.Paths()).front().cache_dir);
  Recorder second;  // another cache directory: no marker, MLProgram is tried (and works now)
  second.Run("coreml:" + file, f.Paths());
  EXPECT_EQ(second.built, (std::vector<std::string>{kMlp}));
}

TEST_F(ProviderLadderTest, ClearingTheCacheClearsTheMarkers) {
  MarkerFixture f;
  Recorder first;
  first.failCreate = {kMlp};
  first.Run("coreml", f.Paths());
  ASSERT_TRUE(fs::exists(f.MarkerOfFirstStep()));
  for (const auto& e : fs::directory_iterator(f.root.path())) fs::remove_all(e.path());
  Recorder second;
  second.Run("coreml", f.Paths());
  EXPECT_EQ(second.built, (std::vector<std::string>{kMlp}));
}
#endif

// ---- run failures ----------------------------------------------------------

TEST_F(ProviderLadderTest, ProviderFailedCodeOnlyOffCpu) {
  EXPECT_EQ(ProviderFailedCode("TTS", "cpu"), "");
  EXPECT_EQ(ProviderFailedCode("TTS", ""), "");
  EXPECT_EQ(ProviderFailedCode("TTS", "coreml"), "TTS_PROVIDER_FAILED");
  EXPECT_EQ(ProviderFailedCode("SPEAKER_EMBEDDING", "nnapi"), "SPEAKER_EMBEDDING_PROVIDER_FAILED");
  EXPECT_EQ(ProviderFailedMessage("Run failed", "coreml"), "Run failed (execution provider coreml)");
  EXPECT_EQ(ProviderName("coreml:/x/y.config"), "coreml");
  EXPECT_EQ(ProviderName(" CPU "), "cpu");
  EXPECT_EQ(ProviderName(""), "cpu");
}

// ---- real Core ML (host ONNX Runtime) ---------------------------------------

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, ProbeCompilesTheEmbeddedModel) {
  TempDir scratch;
  const CoreMlProbeResult r = ProbeCoreMl({}, scratch.path());
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_TRUE(r.session_created) << r.error;
  EXPECT_TRUE(r.compiled) << r.error;
  EXPECT_TRUE(r.ran);
  EXPECT_TRUE(r.output_matches) << r.error;
  EXPECT_TRUE(r.can_init());
  EXPECT_EQ(r.format, kMlp);
  // The probe cleans up its cache directory.
  EXPECT_TRUE(fs::is_empty(scratch.path()));
}

TEST_F(ProviderLadderTest, ProbeRejectsGarbage) {
  TempDir scratch;
  const CoreMlProbeResult r = ProbeCoreMl({1, 2, 3, 4}, scratch.path());
  EXPECT_FALSE(r.can_init());
  EXPECT_FALSE(r.error.empty());
}

TEST_F(ProviderLadderTest, AvailableProvidersComeFromOrt) {
  ClearOrtAvailableProvidersForTesting();
  const auto names = OrtAvailableProviders();
  EXPECT_NE(std::find(names.begin(), names.end(), "CPUExecutionProvider"), names.end());
  EXPECT_NE(std::find(names.begin(), names.end(), "CoreMLExecutionProvider"), names.end());
}
#endif
