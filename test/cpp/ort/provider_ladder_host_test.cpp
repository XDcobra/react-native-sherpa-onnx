// The init attempt list: strict single attempts, the caller's list in order, the
// pre-check outcomes (platform, OS version, ONNX Runtime's list, sherpa-onnx build
// facts, rejected options), out of memory ending the list, an accelerator's
// device-memory error moving on, and the report JSON.

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <tuple>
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

}  // namespace

namespace {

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

SherpaBuildFacts AllSherpaFacts() {
  SherpaBuildFacts f;
  f.nnapi_runtime_check = true;
  f.coreml_options = true;
  f.nnapi_xnnpack_options = true;
  f.qnn = true;
  f.qnn_engine_config = true;
  return f;
}

// Restores the process-wide test overrides after each test.
class ProviderLadderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetHostFactsForTesting(Android(33));
    SetSherpaBuildFactsForTesting(AllSherpaFacts());
    // The host build lacks XNNPACK / NNAPI: say what a device build lists.
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "QNNExecutionProvider",
                                        "CPUExecutionProvider"});
  }
  void TearDown() override {
    ClearHostFactsForTesting();
    ClearSherpaBuildFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
  }
};

// What the ladder built, and what each provider's build does.
struct Recorder {
  std::vector<std::string> built;
  // provider (as passed) -> how its build ends
  std::map<std::string, std::string> behaviour;  // "false", "throw", "oom", "device_oom"

  ProviderLadderResult Run(std::string_view request,
                           const EngineTraits& kind = EngineTraits(EngineKind::kSherpa, /*qnn=*/true)) {
    return RunProviderLadder(
        request, "test",
        [&](const ProviderStep& step, std::string* error) {
          built.push_back(step.engine_provider);
          const auto it = behaviour.find(step.engine_provider);
          if (it == behaviour.end()) return true;
          if (it->second == "false") {
            *error = "create failed at " + step.engine_provider;
            return false;
          }
          if (it->second == "throw") throw std::runtime_error("create threw at " + step.engine_provider);
          if (it->second == "oom") throw std::bad_alloc();
          // An accelerator's own device-memory error: not process memory.
          if (it->second == "device_oom") throw std::runtime_error("Neural Engine: out of memory");
          return true;
        },
        kind);
  }
};

std::vector<std::string> Outcomes(const ProviderLadderResult& r) {
  std::vector<std::string> out;
  for (const auto& a : r.attempts) {
    out.push_back(a.provider + ":" + a.outcome + (a.reason.empty() ? "" : "/" + a.reason));
  }
  return out;
}

using V = std::vector<std::string>;

}  // namespace

// ---- request and one attempt per entry ------------------------------------------

TEST_F(ProviderLadderTest, RequestIsSplitAndNothingIsAdded) {
  EXPECT_EQ(SplitProviderRequest("cpu"), (V{"cpu"}));
  EXPECT_EQ(SplitProviderRequest("coreml:/a/b.cfg\ncoreml\ncpu"), (V{"coreml:/a/b.cfg", "coreml", "cpu"}));
  EXPECT_EQ(SplitProviderRequest(" xnnpack \n\n"), (V{"xnnpack"}));
  EXPECT_EQ(SplitProviderRequest(""), (V{"cpu"}));
  // A file:// URI is the plain path for every consumer (L8): the sherpa-onnx engines read it too.
  EXPECT_EQ(NormalizeProviderEntry("coreml:file:///a/b%20c.cfg"), "coreml:/a/b c.cfg");
  EXPECT_EQ(NormalizeProviderEntry(" nnapi:FILE://localhost/a/b.cfg "), "nnapi:/a/b.cfg");
  EXPECT_EQ(NormalizeProviderEntry("xnnpack:/a/b.cfg"), "xnnpack:/a/b.cfg");
  EXPECT_EQ(NormalizeProviderEntry("cpu"), "cpu");
  EXPECT_EQ(NormalizeProviderEntry("coreml:file:///a/%zz.cfg"), "coreml:/a/%zz.cfg");
  EXPECT_EQ(NormalizeProviderEntry("coreml:file:///a%2Fb.cfg"), "coreml:/a/b.cfg");
  EXPECT_EQ(SplitProviderRequest("coreml:file:///a/b.cfg\ncpu"), (V{"coreml:/a/b.cfg", "cpu"}));
  EXPECT_EQ(ParseProviderSpec("coreml:file:///no/such.cfg").file, "/no/such.cfg");
  EXPECT_EQ(ProviderName("coreml:/x/y.config"), "coreml");
  EXPECT_EQ(ProviderName(" CPU "), "cpu");
  EXPECT_EQ(ProviderName(""), "cpu");
}

// A file URI that decodes to a control character stays one undecoded entry (never two attempts,
// never a path cut at a NUL) and is rejected as options_rejected.
TEST_F(ProviderLadderTest, AFileUriDecodingToAControlCharacterIsOneRejectedEntry) {
  for (const char* entry : {"coreml:file:///a%0Acpu", "coreml:file:///a%0acpu", "coreml:file:///a%0Dcpu",
                            "nnapi:file:///x.cfg%00junk", "xnnpack:file://localhost/x%09.cfg",
                            "coreml:file:///x%7F.cfg"}) {
    EXPECT_EQ(NormalizeProviderEntry(entry), entry) << entry;
    const V parts = SplitProviderRequest(entry);
    ASSERT_EQ(parts.size(), 1u) << entry;
    EXPECT_EQ(parts[0], entry);
    const ProviderSpec spec = ParseProviderSpec(entry);
    EXPECT_FALSE(spec.error.empty()) << entry;
    EXPECT_NE(spec.error.find("control character"), std::string::npos) << spec.error;
  }
  // %2F is an ordinary path separator.
  EXPECT_EQ(SplitProviderRequest("coreml:file:///a%2Fb.cfg\ncpu"), (V{"coreml:/a/b.cfg", "cpu"}));
}

TEST_F(ProviderLadderTest, CpuBuildsOnceAndIsReported) {
  Recorder r;
  const auto res = r.Run("cpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (V{"cpu"}));
  ASSERT_EQ(res.attempts.size(), 1u);
  EXPECT_EQ(res.attempts[0].outcome, "created");
  EXPECT_EQ(res.attempts[0].reason, "");
  EXPECT_GE(res.attempts[0].duration_ms, 0);
}

TEST_F(ProviderLadderTest, AStringIsStrictlyOneAttempt) {
  // There is no implicit cpu behind a failed accelerator, for any provider.
  for (const char* p : {"xnnpack", "nnapi", "qnn"}) {
    Recorder r;
    r.behaviour[p] = "false";
    const auto res = r.Run(p);
    EXPECT_FALSE(res.ok) << p;
    EXPECT_EQ(r.built, (V{p})) << p;
    ASSERT_EQ(res.attempts.size(), 1u) << p;
    EXPECT_EQ(res.attempts[0].outcome, "failed");
    EXPECT_EQ(res.attempts[0].reason, "create_failed");
    EXPECT_EQ(res.attempts[0].message, std::string("create failed at ") + p);
    EXPECT_TRUE(res.provider_failed) << p;
    EXPECT_FALSE(res.out_of_memory);
  }
}

TEST_F(ProviderLadderTest, ACpuStringThatFailsIsAnInitFailure) {
  Recorder r;
  r.behaviour["cpu"] = "throw";
  const auto res = r.Run("cpu");
  EXPECT_FALSE(res.ok);
  EXPECT_FALSE(res.provider_failed);
  EXPECT_EQ(res.error, "create threw at cpu");
  EXPECT_NE(res.ReportJson().find("\"kind\":\"init_failed\""), std::string::npos);
}

TEST_F(ProviderLadderTest, AListIsTriedInOrderAndStopsAtTheFirstCreated) {
  Recorder r;
  r.behaviour["xnnpack"] = "false";
  r.behaviour["nnapi"] = "throw";
  auto res = r.Run("xnnpack\nnnapi\ncpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (V{"xnnpack", "nnapi", "cpu"}));
  EXPECT_EQ(Outcomes(res), (V{"xnnpack:failed/create_failed", "nnapi:failed/create_failed", "cpu:created"}));

  Recorder first;
  res = first.Run("xnnpack\ncpu");
  EXPECT_EQ(res.execution_provider, "xnnpack");
  EXPECT_EQ(first.built, (V{"xnnpack"}));
  ASSERT_EQ(res.attempts.size(), 1u);
}

TEST_F(ProviderLadderTest, AListWhoseLastEntryIsNotCpuIsAProviderFailure) {
  Recorder r;
  r.behaviour["xnnpack"] = "false";
  r.behaviour["nnapi"] = "false";
  const auto res = r.Run("xnnpack\nnnapi");
  EXPECT_FALSE(res.ok);
  EXPECT_TRUE(res.provider_failed);
  EXPECT_EQ(res.last_provider, "nnapi");
  EXPECT_NE(res.ReportJson().find("\"kind\":\"provider_failed\",\"provider\":\"nnapi\""),
            std::string::npos);
}

TEST_F(ProviderLadderTest, EveryAttemptFailingWithCpuLastIsAnInitFailure) {
  Recorder r;
  r.behaviour["xnnpack"] = "false";
  r.behaviour["cpu"] = "false";
  const auto res = r.Run("xnnpack\ncpu");
  EXPECT_FALSE(res.ok);
  EXPECT_FALSE(res.provider_failed);
  EXPECT_EQ(res.attempts.size(), 2u);
  EXPECT_NE(res.ReportJson().find("\"kind\":\"init_failed\""), std::string::npos);
}

TEST_F(ProviderLadderTest, AnUnknownProviderIsAnUnavailableAttemptNotCpu) {
  Recorder r;
  auto res = r.Run("no-such-provider");
  EXPECT_FALSE(res.ok);
  EXPECT_TRUE(r.built.empty());
  EXPECT_EQ(Outcomes(res), (V{"no-such-provider:unavailable/unknown_provider"}));
  EXPECT_TRUE(res.provider_failed);

  Recorder next;
  res = next.Run("no-such-provider\ncpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(Outcomes(res), (V{"no-such-provider:unavailable/unknown_provider", "cpu:created"}));
}

// ---- the pre-check ------------------------------------------------------------

TEST_F(ProviderLadderTest, NnapiNeedsAndroidApi27) {
  for (int api : {24, 26}) {
    SetHostFactsForTesting(Android(api));
    Recorder r;
    const auto res = r.Run("nnapi", EngineKind::kOwnSession);
    EXPECT_FALSE(res.ok) << api;
    EXPECT_TRUE(r.built.empty()) << api;
    EXPECT_EQ(Outcomes(res), (V{"nnapi:unavailable/os_version"})) << api;
  }
  for (int api : {27, 33, 35}) {
    SetHostFactsForTesting(Android(api));
    Recorder r;
    const auto res = r.Run("nnapi", EngineKind::kOwnSession);
    EXPECT_TRUE(res.ok) << api;
    EXPECT_EQ(res.execution_provider, "nnapi") << api;
  }
}

// The OS boundaries, for an own session and for a sherpa engine alike: NNAPI from API 27,
// Core ML from iOS 15.1, the Neural Engine compute units from iOS 16.
TEST_F(ProviderLadderTest, OsBoundariesOfNnapiAndCoreMlForEveryEngineKind) {
  for (EngineKind kind : {EngineKind::kOwnSession, EngineKind::kSherpa}) {
    for (const auto& c : {std::make_pair(26, false), std::make_pair(27, true), std::make_pair(34, true),
                          std::make_pair(35, true)}) {
      SetHostFactsForTesting(Android(c.first));
      Recorder r;
      const auto res = r.Run("nnapi", kind);
      EXPECT_EQ(res.ok, c.second) << "api " << c.first;
      if (!c.second) {
        EXPECT_EQ(Outcomes(res), (V{"nnapi:unavailable/os_version"})) << "api " << c.first;
      } else {
        EXPECT_EQ(res.execution_provider, "nnapi") << "api " << c.first;
      }
    }
    const std::vector<std::pair<int, int>> ios = {{15, 0}, {15, 1}, {16, 0}, {17, 0}, {26, 0}};
    for (const auto& v : ios) {
      SetHostFactsForTesting(Ios(v.first, v.second));
      Recorder r;
      const auto res = r.Run("coreml", kind);
      const bool supported = v.first > 15 || v.second >= 1;
      EXPECT_EQ(res.ok, supported) << "ios " << v.first << "." << v.second;
      if (!supported) EXPECT_EQ(Outcomes(res), (V{"coreml:unavailable/os_version"}));
    }
  }
  TempDir dir;
  const std::string file = dir.Write("neural.config", "MLComputeUnits=CPUAndNeuralEngine\n");
  for (const auto& c : {std::make_tuple(15, 1, false), std::make_tuple(15, 4, false),
                        std::make_tuple(16, 0, true), std::make_tuple(17, 0, true),
                        std::make_tuple(26, 0, true)}) {
    SetHostFactsForTesting(Ios(std::get<0>(c), std::get<1>(c)));
    Recorder r;
    const auto res = r.Run("coreml:" + file);
    EXPECT_EQ(res.ok, std::get<2>(c)) << "ios " << std::get<0>(c) << "." << std::get<1>(c);
    if (!std::get<2>(c)) {
      EXPECT_EQ(Outcomes(res), (V{"coreml:" + file + ":failed/options_rejected"}));
    }
  }
}

TEST_F(ProviderLadderTest, NnapiBelowApi27WithAListLandsOnTheNextEntry) {
  SetHostFactsForTesting(Android(26));
  Recorder r;
  const auto res = r.Run("nnapi\ncpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (V{"cpu"}));
  EXPECT_EQ(Outcomes(res), (V{"nnapi:unavailable/os_version", "cpu:created"}));
}

TEST_F(ProviderLadderTest, SherpaBuildWithoutNnapiMakesItNotCompiledForSherpaEnginesOnly) {
  SetSherpaBuildFactsForTesting(SherpaBuildFacts{});  // the android-21 prebuilt
  for (int api : {27, 33, 35}) {
    SetHostFactsForTesting(Android(api));
    Recorder sherpa;
    auto res = sherpa.Run("nnapi", EngineKind::kSherpa);
    EXPECT_EQ(Outcomes(res), (V{"nnapi:unavailable/not_compiled"})) << api;
    EXPECT_TRUE(sherpa.built.empty());
    Recorder own;
    res = own.Run("nnapi", EngineKind::kOwnSession);
    EXPECT_TRUE(res.ok) << api;
    EXPECT_EQ(res.execution_provider, "nnapi");
  }
  // Below API 27 the OS version is named first.
  SetHostFactsForTesting(Android(24));
  Recorder r;
  EXPECT_EQ(Outcomes(r.Run("nnapi")), (V{"nnapi:unavailable/os_version"}));
}

TEST_F(ProviderLadderTest, PrebuiltVersionCodeIsParsedFromTheTag) {
  EXPECT_EQ(SherpaPrebuiltVersionCode("2.0.1-2"), 20001);
  EXPECT_EQ(SherpaPrebuiltVersionCode("2.0.4-1"), 20004);
  EXPECT_EQ(SherpaPrebuiltVersionCode("2.0.4"), 20004);
  EXPECT_EQ(SherpaPrebuiltVersionCode("1.12.31"), 11231);
  EXPECT_EQ(SherpaPrebuiltVersionCode("10.2.3-rc1"), 100203);
  for (const char* garbage : {"", "unknown", "v2.0.1", "2.0", "2..1", "2.0.x", "2.100.1", "-1.0.0"}) {
    EXPECT_EQ(SherpaPrebuiltVersionCode(garbage), 0) << garbage;
  }
}

TEST_F(ProviderLadderTest, BuildFactsComeFromThePrebuiltVersion) {
  const HostPlatform android = HostPlatform::kAndroid;
  // The android-21 prebuilts: nothing but QNN (arm64 only).
  SherpaBuildFacts f = DeriveSherpaBuildFacts("2.0.1-2", "", android, true);
  EXPECT_FALSE(f.nnapi_runtime_check);
  EXPECT_FALSE(f.coreml_options);
  EXPECT_FALSE(f.nnapi_xnnpack_options);
  EXPECT_TRUE(f.qnn);
  // No sherpa-onnx C API forwards a QNN configuration: never from a version.
  EXPECT_FALSE(f.qnn_engine_config);
  EXPECT_FALSE(DeriveSherpaBuildFacts("2.0.9-1", "", android, true).qnn_engine_config);
  EXPECT_FALSE(DeriveSherpaBuildFacts("2.0.1-2", "", android, false).qnn);
  EXPECT_FALSE(DeriveSherpaBuildFacts("2.0.1-1", "", HostPlatform::kIos, true).qnn);
  // 2.0.4: UP-1 and #4353 (Q4), never UP-2 from a version.
  f = DeriveSherpaBuildFacts("2.0.4-1", "", android, true);
  EXPECT_TRUE(f.nnapi_runtime_check);
  EXPECT_TRUE(f.coreml_options);
  EXPECT_FALSE(f.nnapi_xnnpack_options);
  f = DeriveSherpaBuildFacts("9.0.0-1", "", HostPlatform::kIos, true);
  EXPECT_FALSE(f.nnapi_xnnpack_options);
  // An unknown version is the conservative answer.
  EXPECT_EQ(DeriveSherpaBuildFacts("garbage", "", android, true), SherpaBuildFacts{});
  EXPECT_EQ(DeriveSherpaBuildFacts("", "", android, true), SherpaBuildFacts{});
}

TEST_F(ProviderLadderTest, BuildFactsOverrideReplacesTheVersion) {
  // A locally built UP-1 AAR on top of a 2.0.1 tag.
  std::string problem;
  SherpaBuildFacts f =
      DeriveSherpaBuildFacts("2.0.1-2", "nnapi_runtime_check, QNN", HostPlatform::kAndroid, true, &problem);
  EXPECT_TRUE(f.nnapi_runtime_check);
  EXPECT_TRUE(f.qnn);
  EXPECT_FALSE(f.coreml_options);
  EXPECT_TRUE(problem.empty());
  EXPECT_FALSE(f.qnn_engine_config);
  f = DeriveSherpaBuildFacts("2.0.1-2", "qnn,qnn_engine_config", HostPlatform::kAndroid, true, &problem);
  EXPECT_TRUE(f.qnn_engine_config);
  EXPECT_TRUE(problem.empty());
  // A #4353 xcframework.
  f = DeriveSherpaBuildFacts("2.0.1-1", "coreml_options", HostPlatform::kIos, true);
  EXPECT_TRUE(f.coreml_options);
  EXPECT_FALSE(f.nnapi_runtime_check);
  // `none` turns every fact off, also those a version would imply.
  EXPECT_EQ(DeriveSherpaBuildFacts("2.0.4-1", "none", HostPlatform::kAndroid, true), SherpaBuildFacts{});
  f = DeriveSherpaBuildFacts("2.0.4-1", "nnapi_xnnpack_options,bogus", HostPlatform::kAndroid, true,
                             &problem);
  EXPECT_TRUE(f.nnapi_xnnpack_options);
  EXPECT_FALSE(f.coreml_options);
  EXPECT_EQ(problem, "bogus");
  // Blank is unset: the version decides.
  EXPECT_TRUE(DeriveSherpaBuildFacts("2.0.4-1", "  ", HostPlatform::kAndroid, true).coreml_options);
}

TEST_F(ProviderLadderTest, CurrentBuildFactsAreThoseOfThisBuildsDefines) {
  ClearSherpaBuildFactsForTesting();
#if defined(__aarch64__)
  constexpr bool kArm64 = true;
#else
  constexpr bool kArm64 = false;
#endif
  // The host build passes no prebuilt version: the conservative answer.
  EXPECT_EQ(CurrentSherpaBuildFacts(),
            DeriveSherpaBuildFacts(SHERPA_ONNX_PREBUILT_VERSION, SHERPA_ONNX_BUILD_FACTS,
                                   HostPlatform::kMacos, kArm64));
  EXPECT_EQ(CurrentSherpaBuildFacts(), SherpaBuildFacts{});
}

TEST_F(ProviderLadderTest, CoreMlOnAndroidIsPlatform) {
  Recorder r;
  const auto res = r.Run("coreml\nxnnpack");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "xnnpack");
  EXPECT_EQ(Outcomes(res), (V{"coreml:unavailable/platform", "xnnpack:created"}));
}

TEST_F(ProviderLadderTest, NnapiOnIosIsPlatformAndXnnpackFollowsTheOrtList) {
  SetHostFactsForTesting(Ios(17));
  // An iOS ONNX Runtime built without XNNPACK (the shipped one has it): the list decides.
  SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "CPUExecutionProvider"});
  Recorder r;
  const auto res = r.Run("nnapi\nxnnpack\ncpu");
  EXPECT_EQ(Outcomes(res),
            (V{"nnapi:unavailable/platform", "xnnpack:unavailable/not_compiled", "cpu:created"}));
}

TEST_F(ProviderLadderTest, CoreMlNeedsIos15_1) {
  SetHostFactsForTesting(Ios(15, 0));
  {
    Recorder r;
    EXPECT_EQ(Outcomes(r.Run("coreml")), (V{"coreml:unavailable/os_version"}));
    EXPECT_TRUE(r.built.empty());
  }
  for (auto v : {std::make_pair(15, 1), std::make_pair(16, 0), std::make_pair(17, 0), std::make_pair(26, 0)}) {
    SetHostFactsForTesting(Ios(v.first, v.second));
    Recorder r;
    const auto res = r.Run("coreml");
    EXPECT_TRUE(res.ok) << v.first << "." << v.second;
    EXPECT_EQ(res.execution_provider, "coreml");
    // Plain coreml is ONE attempt on every iOS version: ONNX Runtime's defaults, nothing appended.
    EXPECT_EQ(r.built, (V{"coreml"})) << v.first;
  }
}

TEST_F(ProviderLadderTest, ProviderOrtLacksIsNotCompiledAndNeverCpu) {
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  for (const char* p : {"xnnpack", "nnapi", "qnn", "cuda"}) {
    Recorder r;
    const auto res = r.Run(p, EngineKind::kOwnSession);
    if (std::string(p) == "qnn") {
      // The SDK's own sessions have no QNN path (whatever ONNX Runtime lists).
      EXPECT_EQ(Outcomes(res), (V{"qnn:unavailable/not_compiled"}));
      continue;
    }
    EXPECT_FALSE(res.ok) << p;
    EXPECT_EQ(Outcomes(res), (V{std::string(p) + ":unavailable/not_compiled"})) << p;
    EXPECT_TRUE(r.built.empty());
  }
  // An unknown ONNX Runtime list changes nothing.
  SetOrtAvailableProvidersForTesting({});
  Recorder r;
  EXPECT_TRUE(r.Run("xnnpack").ok);
}

TEST_F(ProviderLadderTest, QnnIsAnOrdinaryPrecheckedAttempt) {
  // Outside Android: platform (sherpa-onnx's speech recognizers exit on a build without QNN).
  for (const HostFacts& host : {Ios(17), HostFacts{}}) {
    SetHostFactsForTesting(host);
    Recorder r;
    EXPECT_EQ(Outcomes(r.Run("qnn\ncpu")), (V{"qnn:unavailable/platform", "cpu:created"}));
    EXPECT_EQ(r.built, (V{"cpu"}));
  }
  SetHostFactsForTesting(Android(33));
  {
    // A sherpa-onnx engine without a QNN implementation: never a silent cpu run.
    Recorder r;
    const auto res = r.Run("qnn", EngineKind::kSherpa);
    EXPECT_EQ(Outcomes(res), (V{"qnn:unavailable/not_compiled"}));
    EXPECT_TRUE(r.built.empty());
    EXPECT_TRUE(res.provider_failed);
  }
  {
    // The SDK's own sessions.
    Recorder r;
    EXPECT_EQ(Outcomes(r.Run("qnn", EngineKind::kOwnSession)), (V{"qnn:unavailable/not_compiled"}));
  }
  {
    // A sherpa-onnx build without QNN (an armeabi-v7a or locally built library).
    SherpaBuildFacts facts = AllSherpaFacts();
    facts.qnn = false;
    SetSherpaBuildFactsForTesting(facts);
    Recorder r;
    const auto res = r.Run("qnn");
    EXPECT_EQ(Outcomes(res), (V{"qnn:unavailable/not_compiled"}));
    EXPECT_NE(res.attempts[0].message.find("no QNN compiled in"), std::string::npos);
    SetSherpaBuildFactsForTesting(AllSherpaFacts());
  }
  {
    // A sherpa-onnx C API without a QNN configuration (every prebuilt today): sherpa-onnx would
    // start QNN with an empty backend library and crash, so the attempt never starts.
    SherpaBuildFacts facts = AllSherpaFacts();
    facts.qnn_engine_config = false;
    SetSherpaBuildFactsForTesting(facts);
    Recorder r;
    const auto res = r.Run("qnn");
    EXPECT_EQ(Outcomes(res), (V{"qnn:unavailable/not_compiled"}));
    EXPECT_NE(res.attempts[0].message.find("passes no QNN backend library"), std::string::npos);
    EXPECT_TRUE(r.built.empty());
    Recorder r2;
    EXPECT_EQ(Outcomes(r2.Run("qnn\ncpu")), (V{"qnn:unavailable/not_compiled", "cpu:created"}));
    SetSherpaBuildFactsForTesting(AllSherpaFacts());
  }
  {
    // QNN in the build and an engine with a QNN implementation: built, nothing else added.
    SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});  // sherpa-onnx's QNN is not ORT's EP
    Recorder r;
    const auto res = r.Run("qnn");
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(r.built, (V{"qnn"}));
  }
}

TEST_F(ProviderLadderTest, ACallerFileThatCannotBeReadIsOptionsRejected) {
  Recorder r;
  const auto res = r.Run("xnnpack:/no/such/provider.config\ncpu");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(Outcomes(res), (V{"xnnpack:/no/such/provider.config:failed/options_rejected", "cpu:created"}));
  EXPECT_NE(res.attempts[0].message.find("/no/such/provider.config"), std::string::npos);
}

TEST_F(ProviderLadderTest, ACpuFileIsCheckedLikeEveryOtherProvidersFile) {
  // sherpa-onnx exits the process on these, so they never reach an engine.
  for (EngineKind kind : {EngineKind::kSherpa, EngineKind::kOwnSession}) {
    for (const std::string entry : {"cpu:/no/such/provider.config", "cpu:", "cpu:   "}) {
      Recorder r;
      const auto res = r.Run(entry, kind);
      EXPECT_FALSE(res.ok) << entry;
      EXPECT_TRUE(r.built.empty()) << entry;
      ASSERT_EQ(res.attempts.size(), 1u);
      EXPECT_EQ(res.attempts[0].outcome, "failed") << entry;
      EXPECT_EQ(res.attempts[0].reason, "options_rejected") << entry;
      // The last attempt was cpu: an init failure, not a provider failure.
      EXPECT_FALSE(res.provider_failed);
    }
  }
  TempDir dir;
  const std::string file = dir.Write("cpu.config", "SessionConfig.mlas.disable_kleidiai=1\n");
  Recorder r;
  const auto res = r.Run("cpu:" + file);
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
}

TEST_F(ProviderLadderTest, CoreMlNeuralEngineUnitsAreRejectedBeforeIos16) {
  TempDir dir;
  const std::string file = dir.Write("p.config", "MLComputeUnits=CPUAndNeuralEngine\n");
  SetHostFactsForTesting(Ios(15, 4));
  {
    Recorder r;
    const auto res = r.Run("coreml:" + file + "\ncoreml");
    EXPECT_EQ(Outcomes(res), (V{"coreml:" + file + ":failed/options_rejected", "coreml:created"}));
    EXPECT_NE(res.attempts[0].message.find("iOS 16"), std::string::npos);
    EXPECT_EQ(r.built, (V{"coreml"}));  // no silent remap: the second entry is the caller's own
  }
  for (int major : {16, 17, 26}) {
    SetHostFactsForTesting(Ios(major));
    Recorder r;
    const auto res = r.Run("coreml:" + file);
    EXPECT_TRUE(res.ok) << major;
    EXPECT_EQ(r.built, (V{"coreml:" + file}));
  }
}

// ---- the keys of coreml:<file>, nnapi:<file>, xnnpack:<file>, qnn:<file> (one parser) -------

TEST_F(ProviderLadderTest, OneParserReadsEveryProvidersFile) {
  TempDir dir;
  const std::string file = dir.Write("p.config",
                                     "# comment\nModelFormat = MLProgram\nMLComputeUnits=CPUOnly\n"
                                     "ModelCacheDirectory=/caller/cache\n"
                                     "LogSeverityLevel=1\nSessionConfig.x.y=1\n");
  for (const char* name : {"coreml", "nnapi", "xnnpack", "qnn"}) {
    const ProviderSpec s = ParseProviderSpec(std::string(name) + ":" + file);
    EXPECT_EQ(s.name, name);
    EXPECT_EQ(s.file, file);
    EXPECT_TRUE(s.error.empty()) << name;
    EXPECT_EQ(s.ep_options.at("ModelFormat"), "MLProgram");
    EXPECT_EQ(s.ep_options.at("ModelCacheDirectory"), "/caller/cache");
    EXPECT_EQ(s.ep_options.count("LogSeverityLevel"), 0u);
    EXPECT_EQ(s.session_keys.at("LogSeverityLevel"), "1");
    EXPECT_EQ(s.session_keys.at("SessionConfig.x.y"), "1");
  }
  EXPECT_FALSE(ParseProviderSpec("coreml:/no/such.cfg").error.empty());
  // The same file as a file:// URI reads the same keys.
  const ProviderSpec by_uri = ParseProviderSpec("coreml:file://" + file);
  EXPECT_TRUE(by_uri.error.empty()) << by_uri.error;
  EXPECT_EQ(by_uri.file, file);
  EXPECT_EQ(by_uri.ep_options.at("ModelFormat"), "MLProgram");
  // The SDK's own sessions read an entry the way sherpa-onnx does.
  const OrtProviderAttempt a = OrtProviderAttemptFor("coreml:" + file);
  EXPECT_EQ(a.provider, "coreml");
  EXPECT_EQ(a.Describe(), "CoreML (ModelFormat=MLProgram)");
  EXPECT_EQ(OrtProviderAttemptFor("coreml").Describe(), "CoreML (ModelFormat=NeuralNetwork)");
}

TEST_F(ProviderLadderTest, SherpaEnginesGetTheEntryAsPassed) {
  TempDir dir;
  const std::string file = dir.Write("p.config", "ModelFormat=MLProgram\nLogSeverityLevel=1\n");
  Recorder r;
  SetHostFactsForTesting(Ios(17));
  ASSERT_TRUE(r.Run("coreml:" + file).ok);
  EXPECT_EQ(r.built, (V{"coreml:" + file}));
  // A prebuilt that ignores the provider keys still gets the whole entry: sherpa-onnx
  // applies the session keys of the file (the SDK logs once which keys it ignores).
  SetSherpaBuildFactsForTesting(SherpaBuildFacts{});
  Recorder old;
  ASSERT_TRUE(old.Run("coreml:" + file).ok);
  EXPECT_EQ(old.built, (V{"coreml:" + file}));
  // The SDK's own sessions get the entry too.
  Recorder own;
  ASSERT_TRUE(own.Run("coreml:" + file, EngineKind::kOwnSession).ok);
  EXPECT_EQ(own.built, (V{"coreml:" + file}));
  // So do cpu, xnnpack and nnapi.
  SetHostFactsForTesting(Android(33));
  SetSherpaBuildFactsForTesting(AllSherpaFacts());
  for (const char* name : {"cpu", "xnnpack", "nnapi"}) {
    const std::string other = dir.Write(std::string(name) + ".config", "SessionConfig.a.b=1\n");
    Recorder each;
    ASSERT_TRUE(each.Run(std::string(name) + ":" + other).ok) << name;
    EXPECT_EQ(each.built, (V{std::string(name) + ":" + other})) << name;
  }
}

TEST_F(ProviderLadderTest, SherpaEnginesGetQnnWithoutItsFile) {
  // sherpa-onnx takes its QNN path only for exactly `qnn`.
  TempDir dir;
  const std::string file = dir.Write("qnn.config", "backend_path=libQnnHtp.so\n");
  Recorder r;
  ASSERT_TRUE(r.Run("qnn:" + file).ok);
  EXPECT_EQ(r.built, (V{"qnn"}));
  EXPECT_EQ(r.Run("qnn:" + file).attempts[0].provider, "qnn:" + file);
}

// ---- out of memory and device memory ---------------------------------------------

TEST_F(ProviderLadderTest, OutOfMemoryEndsTheList) {
  Recorder r;
  r.behaviour["xnnpack"] = "oom";
  const auto res = r.Run("xnnpack\ncpu");
  EXPECT_FALSE(res.ok);
  EXPECT_TRUE(res.out_of_memory);
  EXPECT_FALSE(res.provider_failed);
  EXPECT_EQ(r.built, (V{"xnnpack"}));
  EXPECT_EQ(Outcomes(res), (V{"xnnpack:failed/out_of_memory"}));
  EXPECT_NE(res.ReportJson().find("\"kind\":\"out_of_memory\""), std::string::npos);
}

TEST_F(ProviderLadderTest, ProcessAllocationFailureTextEndsTheList) {
  Recorder r;
  auto res = RunProviderLadder(
      "xnnpack\ncpu", "test", [&](const ProviderStep&, std::string*) -> bool {
        throw std::runtime_error("Failed to allocate memory for requested buffer of size 1024");
      },
      EngineKind::kSherpa);
  EXPECT_TRUE(res.out_of_memory);
  EXPECT_EQ(res.attempts.size(), 1u);
}

namespace {
// A sherpa-onnx C API create: it catches every std::exception and returns null.
volatile std::size_t g_huge_allocation = static_cast<std::size_t>(1) << 62;
char* volatile g_sink = nullptr;
const void* FakeCApiCreate(bool allocation_fails) {
  try {
    g_sink = new char[allocation_fails ? g_huge_allocation : 16];
    delete[] g_sink;
    static const int kEngine = 0;
    return allocation_fails ? &kEngine : nullptr;  // a create that failed otherwise
  } catch (const std::exception&) {
    return nullptr;
  }
}
}  // namespace

TEST_F(ProviderLadderTest, AnAllocationFailureSwallowedByTheCApiIsOutOfMemory) {
  Recorder r;
  const auto res = RunProviderLadder(
      "xnnpack\ncpu", "test",
      [&](const ProviderStep& step, std::string* error) {
        r.built.push_back(step.engine_provider);
        if (FakeCApiCreate(/*allocation_fails=*/true) == nullptr) {
          *error = "SherpaOnnxCreateFake returned null";
          return false;
        }
        return true;
      },
      EngineKind::kSherpa);
  EXPECT_FALSE(res.ok);
  EXPECT_TRUE(res.out_of_memory);
  EXPECT_EQ(r.built, (V{"xnnpack"}));  // out of memory ends the list
  EXPECT_EQ(Outcomes(res), (V{"xnnpack:failed/out_of_memory"}));
  EXPECT_NE(res.attempts[0].message.find("SherpaOnnxCreateFake returned null"), std::string::npos);
  EXPECT_FALSE(TakeAllocationFailure());  // the ladder consumed the flag
}

TEST_F(ProviderLadderTest, ANullCreateWithoutAnAllocationFailureIsCreateFailed) {
  const auto res = RunProviderLadder(
      "xnnpack\ncpu", "test",
      [&](const ProviderStep& step, std::string* error) {
        if (step.engine_provider == "xnnpack" && FakeCApiCreate(false) == nullptr) {
          *error = "SherpaOnnxCreateFake returned null";
          return false;
        }
        return true;
      },
      EngineKind::kSherpa);
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(Outcomes(res), (V{"xnnpack:failed/create_failed", "cpu:created"}));
}

TEST_F(ProviderLadderTest, TheNewHandlerKeepsOperatorNewSemantics) {
  // Without a previous handler, operator new still throws std::bad_alloc.
  EXPECT_THROW({ g_sink = new char[g_huge_allocation]; }, std::bad_alloc);
  EXPECT_TRUE(TakeAllocationFailure());
  EXPECT_FALSE(TakeAllocationFailure());
  // A failure on another thread is that thread's.
  std::thread([] { (void)FakeCApiCreate(true); }).join();
  EXPECT_FALSE(TakeAllocationFailure());
}

TEST_F(ProviderLadderTest, AnAcceleratorsDeviceMemoryErrorGoesToTheNextAttempt) {
  SetHostFactsForTesting(Ios(17));
  Recorder r;
  r.behaviour["coreml"] = "device_oom";
  const auto res = r.Run("coreml\ncpu");
  EXPECT_TRUE(res.ok);
  EXPECT_FALSE(res.out_of_memory);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(Outcomes(res), (V{"coreml:failed/create_failed", "cpu:created"}));
  EXPECT_NE(res.attempts[0].message.find("out of memory"), std::string::npos);
  // As the only entry it is a provider failure, never an out-of-memory.
  Recorder only;
  only.behaviour["coreml"] = "device_oom";
  const auto res2 = only.Run("coreml");
  EXPECT_FALSE(res2.out_of_memory);
  EXPECT_TRUE(res2.provider_failed);
}

TEST_F(ProviderLadderTest, OutOfMemoryDetectionIsByTypeOrProcessAllocationText) {
  EXPECT_TRUE(sherpaonnx::IsOutOfMemory(std::bad_alloc()));
  EXPECT_TRUE(sherpaonnx::IsOutOfMemory(std::runtime_error("std::bad_alloc")));
  EXPECT_TRUE(sherpaonnx::IsOutOfMemory(std::runtime_error("Failed to allocate memory for requested buffer")));
  EXPECT_FALSE(sherpaonnx::IsOutOfMemory(std::runtime_error("Neural Engine: out of memory")));
  EXPECT_FALSE(sherpaonnx::IsOutOfMemory(std::runtime_error("NNAPI driver reported out of memory")));
}

// ---- the report --------------------------------------------------------------------

TEST_F(ProviderLadderTest, MessagesAreOneLineAndAtMost400Chars) {
  Recorder r;
  auto res = RunProviderLadder("xnnpack\ncpu", "test", [&](const ProviderStep& s, std::string* error) {
    if (s.engine_provider == "xnnpack") {
      *error = std::string(1000, 'x') + "\nsecond line";
      return false;
    }
    return true;
  }, EngineKind::kSherpa);
  ASSERT_EQ(res.attempts.size(), 2u);
  EXPECT_EQ(res.attempts[0].message.size(), 400u);
  EXPECT_EQ(res.attempts[0].message.find('\n'), std::string::npos);
  EXPECT_EQ(OneLineMessage("a\nb\tc"), "a b c");
  // Never cut inside a UTF-8 sequence.
  const std::string utf8 = std::string(399, 'a') + "\xC3\xA4";
  EXPECT_EQ(OneLineMessage(utf8).size(), 399u);
}

TEST_F(ProviderLadderTest, ReportJsonListsEveryAttempt) {
  SetHostFactsForTesting(Android(26));
  Recorder r;
  r.behaviour["xnnpack"] = "false";
  const auto res = r.Run("nnapi\nxnnpack\ncpu");
  const std::string json = res.ReportJson();
  EXPECT_EQ(json.find("{\"kind\":\"ok\",\"provider\":\"cpu\",\"attempts\":["), 0u) << json;
  EXPECT_NE(json.find("{\"provider\":\"nnapi\",\"outcome\":\"unavailable\",\"reason\":\"os_version\","), std::string::npos)
      << json;
  EXPECT_NE(json.find("\"provider\":\"xnnpack\",\"outcome\":\"failed\",\"reason\":\"create_failed\",\"message\":\"create failed at xnnpack\","),
            std::string::npos)
      << json;
  EXPECT_NE(json.find("{\"provider\":\"cpu\",\"outcome\":\"created\",\"durationMs\":"), std::string::npos) << json;
}

TEST_F(ProviderLadderTest, ReportJsonIsValidUtf8ForAnyBytes) {
  // An emoji (4-byte UTF-8, not Modified UTF-8) and an invalid byte in a config path.
  const std::string emoji = "\xF0\x9F\x98\x80";
  const std::string entry = "xnnpack:/no/such/" + emoji + "/dir\xFF/p.config";
  Recorder r;
  const auto res = r.Run(entry + "\ncpu");
  ASSERT_TRUE(res.ok);
  EXPECT_EQ(res.attempts[0].reason, "options_rejected");
  const std::string json = res.ReportJson();
  EXPECT_EQ(ValidUtf8(json), json) << json;
  EXPECT_NE(json.find(emoji), std::string::npos) << json;
  EXPECT_NE(json.find("dir\xEF\xBF\xBD/p.config"), std::string::npos) << json;
  EXPECT_EQ(json.find('\xFF'), std::string::npos);

  EXPECT_EQ(ValidUtf8("a\xC3\xA4" + emoji), "a\xC3\xA4" + emoji);
  EXPECT_EQ(ValidUtf8("\xE6\xB5"), "\xEF\xBF\xBD");             // truncated
  EXPECT_EQ(ValidUtf8("\xC0\xAF"), "\xEF\xBF\xBD");             // overlong
  EXPECT_EQ(ValidUtf8("\xED\xA0\x80"), "\xEF\xBF\xBD");         // surrogate
  EXPECT_EQ(ValidUtf8("x\x80y"), "x\xEF\xBF\xBDy");               // stray continuation
}

// ---- an engine of several models (offline diarization) -------------------------------

TEST_F(ProviderLadderTest, ModelResultsAreCombinedInOrderWithTheirModel) {
  Recorder seg;
  seg.behaviour["nnapi"] = "false";
  const auto segmentation = seg.Run("nnapi\ncpu", EngineKind::kOwnSession);
  Recorder emb;
  const auto embedding = emb.Run("nnapi\ncpu");  // nnapi creates the sherpa engine here
  const auto r = CombineModelResults({{"segmentation", segmentation}, {"embedding", embedding}});
  EXPECT_TRUE(r.ok);
  // executionProvider: the first model's provider other than cpu, else cpu.
  EXPECT_EQ(r.execution_provider, "nnapi");
  ASSERT_EQ(r.attempts.size(), 3u);
  EXPECT_EQ(r.attempts[0].model, "segmentation");
  EXPECT_EQ(r.attempts[1].model, "segmentation");
  EXPECT_EQ(r.attempts[2].model, "embedding");
  const std::string json = r.ReportJson();
  EXPECT_EQ(json.find("{\"kind\":\"ok\",\"provider\":\"nnapi\",\"attempts\":["), 0u) << json;
  EXPECT_NE(json.find("{\"provider\":\"nnapi\",\"model\":\"segmentation\",\"outcome\":\"failed\""),
            std::string::npos)
      << json;
  EXPECT_NE(json.find("{\"provider\":\"nnapi\",\"model\":\"embedding\",\"outcome\":\"created\""),
            std::string::npos)
      << json;
  // A single-model report has no model field.
  EXPECT_EQ(segmentation.ReportJson().find("\"model\""), std::string::npos);

  // Both on cpu: cpu.
  Recorder a;
  Recorder b;
  EXPECT_EQ(CombineModelResults({{"segmentation", a.Run("cpu")}, {"embedding", b.Run("cpu")}})
                .execution_provider,
            "cpu");
}

TEST_F(ProviderLadderTest, ACombinedFailureIsTheFailingModels) {
  Recorder seg;
  const auto segmentation = seg.Run("cpu", EngineKind::kOwnSession);
  Recorder emb;
  emb.behaviour["xnnpack"] = "false";
  const auto embedding = emb.Run("xnnpack");
  const auto r = CombineModelResults({{"segmentation", segmentation}, {"embedding", embedding}});
  EXPECT_FALSE(r.ok);
  EXPECT_TRUE(r.provider_failed);
  EXPECT_EQ(r.last_provider, "xnnpack");
  ASSERT_EQ(r.attempts.size(), 2u);
  EXPECT_NE(r.ReportJson().find("\"kind\":\"provider_failed\",\"provider\":\"xnnpack\""),
            std::string::npos);
  // The first model failed: the second never ran and is not listed.
  Recorder bad;
  bad.behaviour["cpu"] = "oom";
  const auto only = CombineModelResults({{"segmentation", bad.Run("cpu", EngineKind::kOwnSession)}});
  EXPECT_TRUE(only.out_of_memory);
  EXPECT_NE(only.ReportJson().find("\"kind\":\"out_of_memory\""), std::string::npos);
}

// ---- run failures ------------------------------------------------------------------

TEST_F(ProviderLadderTest, ProviderFailedCodeOnlyOffCpu) {
  EXPECT_EQ(ProviderFailedCode("TTS", "cpu"), "");
  EXPECT_EQ(ProviderFailedCode("TTS", ""), "");
  EXPECT_EQ(ProviderFailedCode("TTS", "coreml"), "TTS_PROVIDER_FAILED");
  EXPECT_EQ(ProviderFailedCode("SPEAKER_EMBEDDING", "nnapi"), "SPEAKER_EMBEDDING_PROVIDER_FAILED");
  EXPECT_EQ(ProviderFailedMessage("Run failed", "coreml"), "Run failed (execution provider coreml)");
}

// ---- real Core ML (host ONNX Runtime) ----------------------------------------------

#if defined(__APPLE__)
TEST_F(ProviderLadderTest, RealCoreMlScratchAppendRejectsUnknownKeys) {
  ClearHostFactsForTesting();
  ClearOrtAvailableProvidersForTesting();
  TempDir dir;
  const std::string file = dir.Write("p.config", "NoSuchCoreMLOption=1\n");
  Recorder r;
  const auto res = r.Run("coreml:" + file + "\ncpu", EngineKind::kOwnSession);
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.execution_provider, "cpu");
  EXPECT_EQ(r.built, (V{"cpu"}));
  ASSERT_GE(res.attempts.size(), 1u);
  EXPECT_EQ(res.attempts[0].reason, "options_rejected");
  EXPECT_NE(res.attempts[0].message.find("NoSuchCoreMLOption"), std::string::npos) << res.attempts[0].message;
}

TEST_F(ProviderLadderTest, AvailableProvidersComeFromOrt) {
  ClearOrtAvailableProvidersForTesting();
  const auto names = OrtAvailableProviders();
  EXPECT_NE(std::find(names.begin(), names.end(), "CPUExecutionProvider"), names.end());
  EXPECT_NE(std::find(names.begin(), names.end(), "CoreMLExecutionProvider"), names.end());
}
#endif
