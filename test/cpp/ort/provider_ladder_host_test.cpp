// Execution-provider configuration and the init fallback: the steps per
// requested provider, the provider string each step hands to the engine, the
// ladder (with a failure forced at every step) and the Core ML session probe.

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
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
    SetCoreMlOsVersionForTesting(17, 0);
    // The plan keeps only providers ONNX Runtime lists (the host build lacks XNNPACK / NNAPI).
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "CPUExecutionProvider"});
  }
  void TearDown() override {
    SetCoreMlOsVersionForTesting(0, 0);
    ClearOrtAvailableProvidersForTesting();
  }
};

std::vector<std::string> Steps(std::string_view provider) {
  std::vector<std::string> out;
  for (const auto& a : PlanOrtProviderAttempts(provider)) out.push_back(a.Describe());
  return out;
}

std::vector<std::string> EngineProviders(std::string_view provider) {
  std::vector<std::string> out;
  for (const auto& s : PlanProviderSteps(provider)) out.push_back(s.engine_provider);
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
  // The Android providers are one step: a create failure fails the init.
  EXPECT_EQ(Steps("xnnpack"), (std::vector<std::string>{"xnnpack"}));
  EXPECT_EQ(Steps("nnapi"), (std::vector<std::string>{"nnapi"}));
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
TEST_F(ProviderLadderTest, Ios17StepsHandOverAnMlProgramFileThenPlainCoreMl) {
  const auto steps = PlanProviderSteps("coreml");
  ASSERT_EQ(steps.size(), 3u);
  // Step 1: a temp config file with ModelFormat=MLProgram and nothing else.
  ASSERT_EQ(steps[0].engine_provider.rfind("coreml:", 0), 0u);
  const std::string file = steps[0].engine_provider.substr(7);
  EXPECT_EQ(fs::path(file).parent_path().filename().string(), "sherpa-onnx-coreml");
  const std::string text = ReadAll(file);
  EXPECT_NE(text.find("ModelFormat=MLProgram\n"), std::string::npos) << text;
  EXPECT_EQ(text.find("MLComputeUnits"), std::string::npos) << text;
  EXPECT_EQ(text.find("ModelCacheDirectory"), std::string::npos) << text;
  // One file per content: the same request reuses it.
  EXPECT_EQ(PlanProviderSteps("coreml").front().engine_provider, steps[0].engine_provider);
  // Step 2: plain `coreml` (ONNX Runtime's defaults), step 3: cpu.
  EXPECT_EQ(steps[1].engine_provider, "coreml");
  EXPECT_TRUE(steps[1].attempt.coreml_options.empty());
  EXPECT_EQ(steps[2].engine_provider, "cpu");
  // The SDK's own sessions read each step string the way sherpa-onnx does.
  EXPECT_EQ(OrtProviderAttemptFor(steps[0].engine_provider).coreml_options.at(kCoreMlModelFormat),
            "MLProgram");
  EXPECT_TRUE(OrtProviderAttemptFor("coreml").coreml_options.empty());
  EXPECT_EQ(OrtProviderAttemptFor("coreml").Describe(), "CoreML (ModelFormat=NeuralNetwork)");
}

TEST_F(ProviderLadderTest, BelowIos17IsPlainCoreMlThenCpu) {
  // On iOS 16 Core ML can abort the process while it loads an ML Program.
  for (int major : {15, 16}) {
    SetCoreMlOsVersionForTesting(major, 0);
    EXPECT_EQ(EngineProviders("coreml"), (std::vector<std::string>{"coreml", "cpu"})) << major;
  }
  SetCoreMlOsVersionForTesting(17, 0);
  EXPECT_EQ(Steps("coreml").front(), "CoreML (ModelFormat=MLProgram)");
}

TEST_F(ProviderLadderTest, CallerFileIsPassedThroughThenCpu) {
  TempDir dir;
  const std::string file = dir.Write("p.config",
                                     "# comment\nModelFormat = MLProgram\nMLComputeUnits=CPUOnly\n"
                                     "ModelCacheDirectory=/caller/cache\n"
                                     "LogSeverityLevel=1\nSessionConfig.x.y=1\n");
  for (int major : {16, 17}) {
    SetCoreMlOsVersionForTesting(major, 0);
    EXPECT_EQ(EngineProviders("coreml:" + file),
              (std::vector<std::string>{"coreml:" + file, "cpu"}))
        << major;
  }
  // The SDK's own sessions apply the file's keys, the caller's cache directory included.
  const OrtProviderAttempt a = OrtProviderAttemptFor("coreml:" + file);
  EXPECT_EQ(a.coreml_options.at(kCoreMlModelFormat), "MLProgram");
  EXPECT_EQ(a.coreml_options.at("MLComputeUnits"), "CPUOnly");
  EXPECT_EQ(a.coreml_options.at(kCoreMlCacheDirectory), "/caller/cache");
  EXPECT_EQ(a.coreml_options.count("LogSeverityLevel"), 0u);
  EXPECT_EQ(a.session_keys.at("LogSeverityLevel"), "1");
  EXPECT_EQ(a.session_keys.at("SessionConfig.x.y"), "1");
  // A file without ModelFormat runs as ONNX Runtime's default.
  const std::string plain = dir.Write("q.config", "MLComputeUnits=CPUAndGPU\n");
  EXPECT_EQ(Steps("coreml:" + plain),
            (std::vector<std::string>{"CoreML (ModelFormat=NeuralNetwork)", "cpu"}));
}

TEST_F(ProviderLadderTest, MissingCallerFileFallsBackToCpu) {
  EXPECT_EQ(Steps("coreml:/no/such/provider.config"), (std::vector<std::string>{"cpu"}));
  EXPECT_EQ(OrtProviderAttemptFor("coreml:/no/such/provider.config").provider, "cpu");
}
#endif

// ---- the ladder, a failure forced at each step ------------------------------

namespace {

struct Recorder {
  std::vector<std::string> built;
  std::vector<std::string> failCreate;
  bool live = false;

  static std::string Name(const ProviderStep& s) { return s.attempt.Describe(); }
  bool Has(const std::vector<std::string>& v, const std::string& n) const {
    return std::find(v.begin(), v.end(), n) != v.end();
  }
  ProviderLadderResult Run(std::string_view provider) {
    std::string current;
    return RunProviderLadder(provider, "test", [&](const ProviderStep& step, std::string* error) {
      current = Name(step);
      built.push_back(current);
      if (Has(failCreate, current)) {
        if (current == "cpu") throw std::runtime_error("create threw at " + current);
        *error = "create failed at " + current;
        return false;
      }
      live = true;
      return true;
    });
  }
};

const char* kMlp = "CoreML (ModelFormat=MLProgram)";
const char* kNn = "CoreML (ModelFormat=NeuralNetwork)";

}  // namespace

TEST_F(ProviderLadderTest, ProviderOrtLacksPlansCpu) {
  // sherpa-onnx and the SDK's own sessions run such a request on cpu; the plan
  // says so, so the engine reports cpu.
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
  const auto res = r.Run("xnnpack");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"cpu"}));
  // An unknown provider list changes nothing.
  SetOrtAvailableProvidersForTesting({});
  EXPECT_EQ(Steps("xnnpack"), (std::vector<std::string>{"xnnpack"}));
}

TEST_F(ProviderLadderTest, CpuBuildsOnce) {
  Recorder r;
  const auto res = r.Run("cpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{"cpu"}));
}

TEST_F(ProviderLadderTest, CpuCreateFailureRejectsWithItsError) {
  Recorder r;
  r.failCreate = {"cpu"};
  const auto res = r.Run("cpu");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(res.error, "create threw at cpu");
}

TEST_F(ProviderLadderTest, XnnpackCreateFailureRejects) {
  Recorder r;
  r.failCreate = {"xnnpack"};
  const auto res = r.Run("xnnpack");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(res.error, "create failed at xnnpack");
  EXPECT_EQ(r.built, (std::vector<std::string>{"xnnpack"}));
  ASSERT_EQ(res.fallbacks.size(), 1u);
  EXPECT_EQ(res.fallbacks[0], "xnnpack create: create failed at xnnpack");
}

TEST_F(ProviderLadderTest, XnnpackWorks) {
  Recorder r;
  const auto res = r.Run("xnnpack");
  EXPECT_EQ(res.execution_provider, "xnnpack");
  EXPECT_EQ(r.built, (std::vector<std::string>{"xnnpack"}));
}

TEST_F(ProviderLadderTest, QnnHasNoFallback) {
  Recorder r;
  r.failCreate = {"qnn"};
  const auto res = r.Run("qnn");
  EXPECT_FALSE(res.ok);
  EXPECT_EQ(r.built, (std::vector<std::string>{"qnn"}));
}

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, CoreMlMlProgramWins) {
  Recorder r;
  const auto res = r.Run("coreml");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "coreml");
  EXPECT_EQ(res.step, kMlp);
  EXPECT_EQ(r.built, (std::vector<std::string>{kMlp}));
}

TEST_F(ProviderLadderTest, CoreMlCreateFailureAtMlProgramUsesNeuralNetwork) {
  Recorder r;
  r.failCreate = {kMlp};
  const auto res = r.Run("coreml");
  EXPECT_EQ(res.execution_provider, "coreml");
  EXPECT_EQ(res.step, kNn);
  EXPECT_EQ(r.built, (std::vector<std::string>{kMlp, kNn}));
}

TEST_F(ProviderLadderTest, CoreMlFailsAtBothFormatsLandsOnCpu) {
  Recorder r;
  r.failCreate = {kMlp, kNn};
  const auto res = r.Run("coreml");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (std::vector<std::string>{kMlp, kNn, "cpu"}));
  EXPECT_EQ(res.fallbacks.size(), 2u);
  EXPECT_TRUE(r.live);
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
  ASSERT_EQ(res.fallbacks.size(), 1u);
  EXPECT_NE(res.fallbacks[0].find("NoSuchCoreMLOption"), std::string::npos) << res.fallbacks[0];
}
#endif

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, NothingIsKeptAcrossInits) {
  // A step that failed in one init is tried again in the next.
  Recorder first;
  first.failCreate = {kMlp};
  ASSERT_TRUE(first.Run("coreml").ok);
  EXPECT_EQ(first.built, (std::vector<std::string>{kMlp, kNn}));
  Recorder second;
  const auto res = second.Run("coreml");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(second.built, (std::vector<std::string>{kMlp}));
  EXPECT_EQ(res.step, kMlp);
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
