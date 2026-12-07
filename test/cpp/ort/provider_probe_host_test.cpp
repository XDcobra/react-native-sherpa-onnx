// The shared execution-provider probe (ort/ProviderProbe.h): the placement check, the output
// comparison with cpu, the pre-check outcomes with injected host facts, and (on an Apple
// host) a real Core ML session. cpu is the baseline everywhere.

#include <gtest/gtest.h>
#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include "ort/CoreMlConfig.h"
#include "ort/ProviderLadder.h"
#include "ort/ProviderProbe.h"

namespace fs = std::filesystem;
using namespace sherpa_onnx;

namespace {

// probe-sign.onnx (96 bytes, scripts/make-probe-models.py): y = Sign(x), float32 (1, 8).
// No execution provider takes Sign, so a session of any provider keeps it on cpu.
const unsigned char kProbeSignModel[] = {
    0x08, 0x08, 0x12, 0x10, 0x73, 0x68, 0x65, 0x72, 0x70, 0x61, 0x2d, 0x6f, 0x6e, 0x6e, 0x78, 0x2d,
    0x74, 0x65, 0x73, 0x74, 0x3a, 0x44, 0x0a, 0x0c, 0x0a, 0x01, 0x78, 0x12, 0x01, 0x79, 0x22, 0x04,
    0x53, 0x69, 0x67, 0x6e, 0x12, 0x0a, 0x70, 0x72, 0x6f, 0x62, 0x65, 0x5f, 0x73, 0x69, 0x67, 0x6e,
    0x5a, 0x13, 0x0a, 0x01, 0x78, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01, 0x12, 0x08, 0x0a, 0x02, 0x08,
    0x01, 0x0a, 0x02, 0x08, 0x08, 0x62, 0x13, 0x0a, 0x01, 0x79, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01,
    0x12, 0x08, 0x0a, 0x02, 0x08, 0x01, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x04, 0x0a, 0x00, 0x10, 0x0d,
};

class TempFile {
 public:
  TempFile(const std::string& content) {
    static int n = 0;
    path_ = (fs::temp_directory_path() /
             ("sherpa-onnx-probe-test-" + std::to_string(::getpid()) + "-" + std::to_string(n++) + ".config"))
                .string();
    std::ofstream(path_) << content;
  }
  ~TempFile() {
    std::error_code ec;
    fs::remove(path_, ec);
  }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

HostFacts Android(int api) {
  HostFacts f;
  f.platform = HostPlatform::kAndroid;
  f.android_api = api;
  return f;
}

HostFacts Ios(int major, int minor = 0) {
  HostFacts f;
  f.platform = HostPlatform::kIos;
  f.os_major = major;
  f.os_minor = minor;
  return f;
}

ProviderProbeRequest Request(const std::string& provider) {
  ProviderProbeRequest r;
  r.provider = provider;
  return r;
}

class ProviderProbeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ClearHostFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
  }
  void TearDown() override {
    ClearHostFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
    SetProbeOutputOffsetForTesting(0.0);
  }
  // What a device build lists (the host ONNX Runtime has Core ML and cpu only).
  static void ListAll() {
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "QNNExecutionProvider",
                                        "CPUExecutionProvider"});
  }
};

}  // namespace

// ---- the comparison ------------------------------------------------------------------------

TEST(ProbeValuesMatchTest, FloatsWithinReducedPrecisionTolerance) {
  EXPECT_TRUE(ProbeValuesMatch({1.0, -2.0, 0.0}, {1.0, -2.0, 0.0}, false));
  EXPECT_TRUE(ProbeValuesMatch({100.0}, {100.9}, false));   // 1 % relative
  EXPECT_FALSE(ProbeValuesMatch({100.0}, {102.5}, false));  // 2.5 %
  EXPECT_TRUE(ProbeValuesMatch({0.0}, {0.009}, false));     // absolute floor
  EXPECT_FALSE(ProbeValuesMatch({0.0}, {0.05}, false));
}

TEST(ProbeValuesMatchTest, IntegersMustBeEqual) {
  EXPECT_TRUE(ProbeValuesMatch({1.0, 2.0}, {1.0, 2.0}, true));
  EXPECT_FALSE(ProbeValuesMatch({1.0, 2.0}, {1.0, 3.0}, true));
}

TEST(ProbeValuesMatchTest, NanAndInfinity) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(ProbeValuesMatch({nan}, {nan}, false));
  EXPECT_FALSE(ProbeValuesMatch({nan}, {1.0}, false));
  EXPECT_FALSE(ProbeValuesMatch({1.0}, {nan}, false));
  EXPECT_TRUE(ProbeValuesMatch({inf}, {inf}, false));
  EXPECT_FALSE(ProbeValuesMatch({inf}, {-inf}, false));
  EXPECT_FALSE(ProbeValuesMatch({inf}, {1e30}, false));
}

TEST(ProbeValuesMatchTest, DifferentSizesNeverMatch) {
  EXPECT_FALSE(ProbeValuesMatch({1.0}, {1.0, 1.0}, false));
  EXPECT_TRUE(ProbeValuesMatch({}, {}, false));
}

// ---- cpu baseline, output mismatch ----------------------------------------------------------

TEST_F(ProviderProbeTest, CpuBuildsAndMatchesItself) {
  const ProviderProbeResult r = ProbeProvider(Request("cpu"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_FALSE(r.has_accelerator);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
  EXPECT_TRUE(r.reason.empty());
}

TEST_F(ProviderProbeTest, ADifferentOutputGivesNoCanInit) {
  SetProbeOutputOffsetForTesting(0.5);
  const ProviderProbeResult r = ProbeProvider(Request("cpu"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "output_mismatch");
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.output_checked);
  EXPECT_FALSE(r.output_matches);
}

TEST_F(ProviderProbeTest, ACallersModelIsTheOneProbed) {
  ProviderProbeRequest req = Request("cpu");
  req.model = ProviderProbeModel();
  EXPECT_TRUE(ProbeProvider(req).can_init);
  req.model = {1, 2, 3, 4};
  const ProviderProbeResult bad = ProbeProvider(req);
  EXPECT_FALSE(bad.can_init);
  EXPECT_EQ(bad.reason, "create_failed");
  EXPECT_FALSE(bad.message.empty());
}

TEST_F(ProviderProbeTest, TheBuiltInModelIsNotEmpty) {
  EXPECT_EQ(ProviderProbeModel().size(), 431u);
}

// ---- the pre-check with injected facts -----------------------------------------------------

TEST_F(ProviderProbeTest, NnapiBelowApi27IsNotUsable) {
  ListAll();
  for (int api : {21, 24, 26}) {
    SetHostFactsForTesting(Android(api));
    const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
    EXPECT_TRUE(r.provider_compiled) << api;
    EXPECT_FALSE(r.can_init) << api;
    EXPECT_EQ(r.reason, "os_version") << api;
    EXPECT_FALSE(r.session_created) << api;
  }
}

TEST_F(ProviderProbeTest, NnapiFromApi27GoesOnToTheSession) {
  ListAll();
  for (int api : {27, 33, 35}) {
    SetHostFactsForTesting(Android(api));
    const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
    EXPECT_TRUE(r.provider_compiled) << api;
    EXPECT_NE(r.reason, "os_version") << api;
    EXPECT_NE(r.reason, "platform") << api;
  }
}

TEST_F(ProviderProbeTest, NnapiOnApple) {
  ListAll();
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "platform");
}

TEST_F(ProviderProbeTest, ACompiledOutProviderIsNotCompiled) {
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  SetHostFactsForTesting(Android(33));
  const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "not_compiled");
}

TEST_F(ProviderProbeTest, AvailableProviderNamesAreLowerCaseAndAlwaysHaveCpu) {
  SetOrtAvailableProvidersForTesting({"QNNExecutionProvider", "NnapiExecutionProvider",
                                      "XnnpackExecutionProvider", "CoreMLExecutionProvider",
                                      "CPUExecutionProvider", "WebGpuExecutionProvider"});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"qnn", "nnapi", "xnnpack", "coreml",
                                                                "cpu", "webgpu"}));
  SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider"});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"coreml", "cpu"}));
  SetOrtAvailableProvidersForTesting({});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"cpu"}));
}

TEST_F(ProviderProbeTest, XnnpackIsAcceleratedWhenCompiled) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_TRUE(r.has_accelerator);
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  r = ProbeProvider(Request("xnnpack"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.has_accelerator);
  EXPECT_FALSE(r.can_init);
}

TEST_F(ProviderProbeTest, XnnpackOnAnIosOnnxRuntimeBuiltWithoutIt) {
  SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "CPUExecutionProvider"});
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "not_compiled");
}

TEST_F(ProviderProbeTest, XnnpackOnIosIsAnOrdinaryProviderWhenListed) {
  SetOrtAvailableProvidersForTesting(
      {"CoreMLExecutionProvider", "XnnpackExecutionProvider", "CPUExecutionProvider"});
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_NE(r.reason, "platform");
}

TEST_F(ProviderProbeTest, CoreMlOnAndroidAndBelowIos15) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  ProviderProbeResult r = ProbeProvider(Request("coreml"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "platform");
  for (int major : {13, 14}) {
    SetHostFactsForTesting(Ios(major));
    r = ProbeProvider(Request("coreml"));
    EXPECT_FALSE(r.can_init) << major;
    EXPECT_EQ(r.reason, "os_version") << major;
  }
  SetHostFactsForTesting(Ios(15, 0));
  EXPECT_EQ(ProbeProvider(Request("coreml")).reason, "os_version");
}

TEST_F(ProviderProbeTest, MessageWithAnEmojiPathIsValidUtf8) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  // A path with a 4-byte character (and a cut-off sequence) comes back in the message.
  const std::string emoji = "/data/local/tmp/\xF0\x9F\x98\x80missing.cfg";
  ProviderProbeResult r = ProbeProvider(Request("nnapi:" + emoji));
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("\xF0\x9F\x98\x80"), std::string::npos) << r.message;
  EXPECT_EQ(ValidUtf8(r.message), r.message);
  EXPECT_NE(r.ToJson().find("\xF0\x9F\x98\x80"), std::string::npos);
  r = ProbeProvider(Request("nnapi:/data/local/tmp/bad\xF0\x9F"));
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_EQ(ValidUtf8(r.message), r.message);
  EXPECT_EQ(ValidUtf8(r.ToJson()), r.ToJson());
}

TEST_F(ProviderProbeTest, NeuralEngineComputeUnitsNeedIos16) {
  ListAll();
  TempFile file("MLComputeUnits=CPUAndNeuralEngine\n");
  SetHostFactsForTesting(Ios(15, 4));
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("iOS 16"), std::string::npos) << r.message;
}

TEST_F(ProviderProbeTest, AnAcceleratorHintIsTheCoreMlAnswer) {
  ListAll();
  SetHostFactsForTesting(Android(33));  // fails early; the accelerator answer is independent
  ProviderProbeRequest req = Request("coreml");
  EXPECT_FALSE(ProbeProvider(req).has_accelerator);
  req.accelerator_hint = 0;
  EXPECT_FALSE(ProbeProvider(req).has_accelerator);
  req.accelerator_hint = 1;
  EXPECT_TRUE(ProbeProvider(req).has_accelerator);
}

TEST_F(ProviderProbeTest, UnknownProviderAndUnreadableFile) {
  EXPECT_EQ(ProbeProvider(Request("tpu")).reason, "unknown_provider");
  const ProviderProbeResult r = ProbeProvider(Request("cpu:/no/such/file.config"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
}

TEST_F(ProviderProbeTest, QnnPreChecksKeepTheirOwnRules) {
  ListAll();
  SetHostFactsForTesting(Ios(17));
  EXPECT_EQ(ProbeProvider(Request("qnn")).reason, "platform");
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  SetHostFactsForTesting(Android(33));
  ProviderProbeResult r = ProbeProvider(Request("qnn"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_EQ(r.reason, "not_compiled");
  // Compiled in: without a model there is nothing to probe (the bridge passes the QNN test model).
  ListAll();
  r = ProbeProvider(Request("qnn"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "create_failed");
}

// ---- result JSON --------------------------------------------------------------------------

TEST(ProviderProbeResultTest, JsonHasTheThreeAnswersAndTheReason) {
  ProviderProbeResult r;
  r.provider_compiled = true;
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":false,"canInit":false})");
  r.has_accelerator = true;
  r.reason = "no_nodes";
  r.message = "say \"hi\"\n";
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":true,"canInit":false,)"
                        R"("reason":"no_nodes","message":"say \"hi\"\n"})");
  r.can_init = true;
  r.reason.clear();
  r.message.clear();
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":true,"canInit":true})");
}

#if defined(__APPLE__)
// ---- a real Core ML session (the host ONNX Runtime lists Core ML) --------------------------

TEST_F(ProviderProbeTest, CoreMlTakesTheBuiltInModelAndMatchesCpu) {
  ProviderProbeRequest req = Request("coreml");
  req.accelerator_hint = 1;
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_TRUE(r.has_accelerator);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.placement_known);
  EXPECT_GE(r.partitions, 1u);
  EXPECT_GE(r.ep_nodes, 1u);
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
}

TEST_F(ProviderProbeTest, CoreMlWithAnMlProgramFile) {
  TempFile file("ModelFormat=MLProgram\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_GE(r.ep_nodes, 1u);
}

TEST_F(ProviderProbeTest, CoreMlOnIos17BuildsThroughTheSameParser) {
  SetHostFactsForTesting(Ios(17));
  TempFile file("ModelFormat=MLProgram\nMLComputeUnits=CPUAndNeuralEngine\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_NE(r.reason, "os_version");
  EXPECT_NE(r.reason, "options_rejected") << r.message;
}

TEST_F(ProviderProbeTest, CoreMlRejectsAnUnknownKey) {
  TempFile file("NoSuchCoreMLOption=1\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("NoSuchCoreMLOption"), std::string::npos) << r.message;
}

TEST_F(ProviderProbeTest, CoreMlThatTakesNoNodeIsNotUsable) {
  ProviderProbeRequest req = Request("coreml");
  req.model.assign(kProbeSignModel, kProbeSignModel + sizeof(kProbeSignModel));
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.placement_known);
  EXPECT_EQ(r.ep_nodes, 0u);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "no_nodes");
}

TEST_F(ProviderProbeTest, CoreMlOutputMismatchIsCaught) {
  SetProbeOutputOffsetForTesting(1.0);
  const ProviderProbeResult r = ProbeProvider(Request("coreml"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "output_mismatch");
  EXPECT_GE(r.ep_nodes, 1u);
}

TEST_F(ProviderProbeTest, CoreMlWithGarbageModel) {
  ProviderProbeRequest req = Request("coreml");
  req.model = {1, 2, 3, 4};
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "create_failed");
}
#endif
