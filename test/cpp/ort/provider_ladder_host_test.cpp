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
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <thread>
#include <vector>

#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "ort/QnnRuntime.h"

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


/** A sherpa-onnx engine whose model files are QNN context binaries for SM8650 (System API: ok). */
EngineTraits QnnPackEngine() {
  ModelFacts pack;
  pack.required_provider = "qnn";
  pack.qnn_target = [] {
    QnnTargetFacts t;
    t.status = "ok";
    t.soc = "SM8650";
    t.soc_id = 57;
    return t;
  };
  return EngineTraits(EngineKind::kSherpa, true, pack);
}

/** While alive (and `on`): an SM8650 device and the stub QNN libraries. */
struct QnnPackScope {
  bool on;
  explicit QnnPackScope(bool o) : on(o) {
    if (!on) return;
    SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
    HostFacts f = Android(33);
    f.soc_manufacturer = "QTI";
    f.soc_model = "SM8650";
    SetHostFactsForTesting(f);
  }
  ~QnnPackScope() {
    if (!on) return;
    SetQnnLibrariesForTesting("", "");
    SetHostFactsForTesting(Android(33));
  }
};

// Restores the process-wide test overrides after each test.
class ProviderLadderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetHostFactsForTesting(Android(33));
    // The host build lacks XNNPACK / NNAPI: say what a device build lists.
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "QNNExecutionProvider",
                                        "CPUExecutionProvider"});
  }
  void TearDown() override {
    ClearHostFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
  }
};

TEST_F(ProviderLadderTest, EngineBuildSharesEnvironmentAndExcludesPreparation) {
  for (auto kind : {EngineKind::kSherpa, EngineKind::kOwnSession}) {
    auto result = RunProviderLadder(
        "cpu", "test",
        [](const ProviderStep&, std::string*) {
          std::thread contender([] {
            std::unique_lock writer(NativeEnvMutex(), std::try_to_lock);
            EXPECT_FALSE(writer.owns_lock());
            if (!writer.owns_lock()) {
              std::shared_lock reader(NativeEnvMutex(), std::try_to_lock);
              EXPECT_TRUE(reader.owns_lock());
            }
          });
          contender.join();
          return true;
        },
        kind);
    EXPECT_TRUE(result.ok);
  }
}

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
    // qnn: an engine whose model files are QNN context binaries of this device's SoC.
    const bool qnn = std::string(p) == "qnn";
    QnnPackScope scope(qnn);
    const auto res = qnn ? r.Run(p, QnnPackEngine()) : r.Run(p);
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
    // QNN in the build and an engine with a QNN implementation: built, nothing else added.
    SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});  // sherpa-onnx's QNN is not ORT's EP
    // The engine's model files are QNN context binaries for this device's SoC.
    SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
    HostFacts snapdragon = Android(33);
    snapdragon.soc_manufacturer = "QTI";
    snapdragon.soc_model = "SM8650";
    SetHostFactsForTesting(snapdragon);
    ModelFacts pack;
    pack.required_provider = "qnn";
    pack.qnn_target = [] {
      QnnTargetFacts t;
      t.status = "ok";
      t.soc = "SM8650";
      return t;
    };
    Recorder r;
    const auto res = r.Run("qnn", EngineTraits(EngineKind::kSherpa, true, pack));
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(r.built, (V{"qnn"}));
    // An ONNX model: qnn has nothing to load.
    Recorder onnx;
    EXPECT_EQ(Outcomes(onnx.Run("qnn")), (V{"qnn:unavailable/model_mismatch"}));
    SetQnnLibrariesForTesting("", "");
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

// The pre-check's scratch append is real ONNX Runtime code and runs only where the host facts are
// this build's own, so these tests use the real host facts (not the Android ones of SetUp). The
// available-provider list is still the faked one of SetUp. The messages are asserted because a host
// ONNX Runtime without XNNPACK fails the scratch append anyway: without ParseXnnpackOptions the
// outcome alone would be the same.
TEST_F(ProviderLadderTest, XnnpackOptionsOtherThanIntraOpNumThreadsAreRejectedForBothEngineKinds) {
  ClearHostFactsForTesting();
  TempDir dir;
  const std::string unknown_key = dir.Write("unknown.config", "foo=1\n");
  const std::string negative = dir.Write("negative.config", "intra_op_num_threads=-1\n");
  const std::string valid = dir.Write("valid.config", "intra_op_num_threads=2\n");
  for (EngineKind kind : {EngineKind::kSherpa, EngineKind::kOwnSession}) {
    for (const auto& [file, expected] : std::vector<std::pair<std::string, std::string>>{
             {unknown_key, "Unknown XNNPACK option: foo"}, {negative, "Invalid value '-1'"}}) {
      Recorder r;
      const auto res = r.Run("xnnpack:" + file, kind);
      EXPECT_FALSE(res.ok) << file;
      EXPECT_TRUE(r.built.empty()) << file;
      ASSERT_EQ(res.attempts.size(), 1u) << file;
      EXPECT_EQ(res.attempts[0].outcome, "failed") << file;
      EXPECT_EQ(res.attempts[0].reason, "options_rejected") << file;
      EXPECT_TRUE(res.provider_failed) << file;
      EXPECT_NE(res.attempts[0].message.find(expected), std::string::npos)
          << file << ": " << res.attempts[0].message;
    }
    // Control: a valid file is not rejected by the option parser (it may still fail the scratch
    // append on a host ONNX Runtime without XNNPACK, with another message).
    Recorder r;
    const auto res = r.Run("xnnpack:" + valid, kind);
    ASSERT_GE(res.attempts.size(), 1u);
    EXPECT_EQ(res.attempts[0].message.find("Unknown XNNPACK option"), std::string::npos)
        << res.attempts[0].message;
    EXPECT_EQ(res.attempts[0].message.find("Invalid value"), std::string::npos)
        << res.attempts[0].message;
  }
}

TEST_F(ProviderLadderTest, XnnpackThreadCountAndSessionKeysPassThePreCheck) {
  ClearHostFactsForTesting();
  // The accepted file reaches ONNX Runtime's own XNNPACK append: only a host ONNX Runtime that
  // lists XNNPACK can say it passes.
  ClearOrtAvailableProvidersForTesting();
  const auto available = OrtAvailableProviders();
  if (std::find(available.begin(), available.end(), "XnnpackExecutionProvider") == available.end()) {
    GTEST_SKIP() << "this host ONNX Runtime has no XnnpackExecutionProvider, so the append that the "
                    "pre-check performs cannot succeed here; the rejection paths are covered above";
  }
  TempDir dir;
  const std::string file = dir.Write(
      "ok.config", "intra_op_num_threads=0\nSessionConfig.session.intra_op.allow_spinning=0\n");
  for (EngineKind kind : {EngineKind::kSherpa, EngineKind::kOwnSession}) {
    Recorder r;
    const auto res = r.Run("xnnpack:" + file, kind);
    EXPECT_TRUE(res.ok);
    ASSERT_EQ(res.attempts.size(), 1u);
    EXPECT_EQ(res.attempts[0].outcome, "created");
    EXPECT_EQ(r.built, (V{"xnnpack:" + file}));
  }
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
  // The SDK's own sessions get the entry too.
  Recorder own;
  ASSERT_TRUE(own.Run("coreml:" + file, EngineKind::kOwnSession).ok);
  EXPECT_EQ(own.built, (V{"coreml:" + file}));
  // So do cpu, xnnpack and nnapi.
  SetHostFactsForTesting(Android(33));
  for (const char* name : {"cpu", "xnnpack", "nnapi"}) {
    const std::string other = dir.Write(std::string(name) + ".config", "SessionConfig.a.b=1\n");
    Recorder each;
    ASSERT_TRUE(each.Run(std::string(name) + ":" + other).ok) << name;
    EXPECT_EQ(each.built, (V{std::string(name) + ":" + other})) << name;
  }
}

TEST_F(ProviderLadderTest, SherpaEnginesGetQnnWithoutItsFile) {
  // sherpa-onnx takes its QNN path only for exactly `qnn`; the file's htp_perf_mode reaches the
  // engine's qnn_config (QnnEngineOptionsOf), any other key is rejected before anything is built.
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  HostFacts snapdragon = Android(34);
  snapdragon.soc_manufacturer = "QTI";
  snapdragon.soc_model = "SM8650";
  SetHostFactsForTesting(snapdragon);
  ModelFacts pack;
  pack.required_provider = "qnn";
  pack.qnn_target = [] {
    QnnTargetFacts t;
    t.status = "ok";
    t.soc = "SM8650";
    return t;
  };
  const EngineTraits engine(EngineKind::kSherpa, true, pack);
  TempDir dir;
  const std::string file = dir.Write("qnn.config", "htp_perf_mode=1\n");
  Recorder r;
  ASSERT_TRUE(r.Run("qnn:" + file, engine).ok);
  EXPECT_EQ(r.built, (V{"qnn"}));
  EXPECT_EQ(r.Run("qnn:" + file, engine).attempts[0].provider, "qnn:" + file);
  const std::string ort = dir.Write("ort.config", "backend_path=libQnnHtp.so\n");
  Recorder rejected;
  EXPECT_EQ(Outcomes(rejected.Run("qnn:" + ort, engine)), (V{"qnn:" + ort + ":failed/options_rejected"}));
  EXPECT_TRUE(rejected.built.empty());
  SetQnnLibrariesForTesting("", "");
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

TEST(NativeCreateNullMessageTest, NamesTheCallAndThePossibleCauses) {
  const std::string create = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateFake");
  EXPECT_EQ(create.rfind("SherpaOnnxCreateFake failed: ", 0), 0u);
  EXPECT_NE(create.find("returned null"), std::string::npos);
  EXPECT_NE(create.find("out of memory"), std::string::npos);
  EXPECT_NE(create.find("provider"), std::string::npos);
  // " failed: " keeps the Kotlin mapping at PUNCTUATION_FAILED (not "not found"/"empty").
  const std::string run = sherpaonnx::NativeRunNullMessage("SherpaOnnxFakeRun");
  EXPECT_NE(run.find(" failed: "), std::string::npos);
  EXPECT_NE(run.find("run returned null"), std::string::npos);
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

TEST_F(ProviderLadderTest, ClassifyPipelineFailureKeepsTheCodeOfACodedFailureOnly) {
  const SoCodedError lexicon("TTS_LEXICON_MISSING", "model needs a lexicon");
  const std::vector<std::string> fatal = {"TTS_LEXICON_MISSING"};

  // A coded failure keeps its code; a fatal code stops the pipeline.
  const auto tts = ClassifyPipelineFailure(&lexicon, "TTS_OUT_OF_MEMORY", fatal);
  EXPECT_EQ(tts.module_code, "TTS_LEXICON_MISSING");
  EXPECT_TRUE(tts.module_code_fatal);
  EXPECT_TRUE(tts.fatal());

  // The same text uncoded is not read for a code.
  const std::runtime_error text("TTS_LEXICON_MISSING: model needs a lexicon");
  const auto other = ClassifyPipelineFailure(&text, "TTS_OUT_OF_MEMORY", fatal);
  EXPECT_TRUE(other.module_code.empty());
  EXPECT_FALSE(other.fatal());

  // A coded code that is not fatal is kept but does not stop the pipeline.
  const SoCodedError generic("TTS_EMPTY_TEXT", "nothing to say");
  const auto kept = ClassifyPipelineFailure(&generic, "TTS_OUT_OF_MEMORY", fatal);
  EXPECT_EQ(kept.module_code, "TTS_EMPTY_TEXT");
  EXPECT_FALSE(kept.fatal());

  // The module's out-of-memory code, a provider code and a failure that names a buffer are fatal.
  const SoCodedError oom("TTS_OUT_OF_MEMORY", "no memory");
  EXPECT_TRUE(ClassifyPipelineFailure(&oom, "TTS_OUT_OF_MEMORY").out_of_memory);
  const SoCodedError provider("TTS_PROVIDER_FAILED", "boom (execution provider coreml)");
  EXPECT_TRUE(ClassifyPipelineFailure(&provider, "TTS_OUT_OF_MEMORY").provider_failed);
  SoError gone;
  gone.code = "TTS_BUFFER_NOT_FOUND";
  gone.message = "Output live audio buffer a was released while the pipeline ran";
  gone.bufferId = "a";
  gone.bufferRole = "output";
  gone.bufferKind = "liveAudio";
  const SoCodedError named(gone);
  const auto goneKind = ClassifyPipelineFailure(&named, "TTS_OUT_OF_MEMORY");
  EXPECT_TRUE(goneKind.names_buffer);
  EXPECT_TRUE(goneKind.fatal());
}

TEST_F(ProviderLadderTest, ProviderFailureCodeReadsOnlyAProviderFailureText) {
  EXPECT_EQ(sherpaonnx::ProviderFailureCode("STT_PROVIDER_FAILED: boom (execution provider coreml)"),
            "STT_PROVIDER_FAILED");
  EXPECT_EQ(sherpaonnx::ProviderFailureCode("STT_FAILED: boom"), "");
  EXPECT_EQ(sherpaonnx::ProviderFailureCode("Decode failed: STT_PROVIDER_FAILED: x"), "");
  EXPECT_EQ(sherpaonnx::ProviderFailureCode(""), "");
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

// ---- qnn:<file> of the sherpa-onnx engines: htp_perf_mode (one parser) ------------------------

TEST(QnnEngineOptions, OnlyHtpPerfModeWithABooleanValue) {
  QnnEngineOptions o;
  std::string error;
  EXPECT_TRUE(ParseQnnEngineOptions({}, {}, &o, &error));
  EXPECT_FALSE(o.htp_perf_mode);
  for (const char* v : {"1", "true", "TRUE"}) {
    EXPECT_TRUE(ParseQnnEngineOptions({{"htp_perf_mode", v}}, {}, &o, &error)) << v;
    EXPECT_TRUE(o.htp_perf_mode) << v;
  }
  for (const char* v : {"0", "false"}) {
    EXPECT_TRUE(ParseQnnEngineOptions({{"htp_perf_mode", v}}, {}, &o, &error)) << v;
    EXPECT_FALSE(o.htp_perf_mode) << v;
  }
  EXPECT_FALSE(ParseQnnEngineOptions({{"htp_perf_mode", "yes"}}, {}, &o, &error));
  EXPECT_NE(error.find("htp_perf_mode"), std::string::npos) << error;
  // ONNX Runtime's QNN EP options are not sherpa-onnx's.
  EXPECT_FALSE(ParseQnnEngineOptions({{"htp_performance_mode", "burst"}}, {}, &o, &error));
  EXPECT_EQ(error, "Unknown QNN option: htp_performance_mode");
  EXPECT_FALSE(ParseQnnEngineOptions({{"backend_path", "libQnnHtp.so"}}, {}, &o, &error));
  EXPECT_FALSE(ParseQnnEngineOptions({}, {{"SessionConfig.a.b", "1"}}, &o, &error));
}

TEST(QnnEngineOptions, TheStepCarriesTheFileValue) {
  ProviderSpec spec;
  spec.name = "qnn";
  spec.raw = "qnn:/x";
  spec.file = "/x";
  spec.ep_options = {{"htp_perf_mode", "1"}};
  const ProviderStep step = MakeProviderStep(spec, EngineTraits(EngineKind::kSherpa, true));
  EXPECT_EQ(step.engine_provider, "qnn");
  EXPECT_TRUE(QnnEngineOptionsOf(step).htp_perf_mode);
  spec.ep_options.clear();
  EXPECT_FALSE(QnnEngineOptionsOf(MakeProviderStep(spec, EngineTraits(EngineKind::kSherpa, true))).htp_perf_mode);
}

// ---- The model files in the pre-check (Q6): model_mismatch, runtime_missing -------------------
// The matrix {qnn, cpu, xnnpack, nnapi, coreml} x {ONNX model, QNN set} x device x what the QNN
// System API says about the binaries: exactly one outcome and reason per cell, nothing built
// unless the cell says created.

namespace {

HostFacts Device(const char* man, const char* model, HostPlatform p = HostPlatform::kAndroid) {
  HostFacts f;
  f.platform = p;
  if (p == HostPlatform::kAndroid) f.android_api = 34;
  if (p == HostPlatform::kIos) f.os_major = 17;
  f.soc_manufacturer = man;
  f.soc_model = model;
  return f;
}

ModelFacts QnnSet(const std::string& status, const std::string& soc, int* reads) {
  ModelFacts m;
  m.required_provider = "qnn";
  m.qnn_target = [status, soc, reads] {
    ++*reads;
    QnnTargetFacts t;
    t.status = status;
    t.soc = soc;
    t.soc_id = soc == "SM8650" ? 57 : soc == "SM8750" ? 69 : 0;
    return t;
  };
  return m;
}

std::string Cell(const std::string& provider, const ModelFacts& model) {
  Recorder r;
  const auto res = r.Run(provider, EngineTraits(EngineKind::kSherpa, true, model));
  const auto& a = res.attempts.at(0);
  return a.outcome + (a.reason.empty() ? "" : "/" + a.reason);
}

}  // namespace

TEST_F(ProviderLadderTest, ModelFilesDecideBeforeAnythingIsBuilt) {
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  const HostFacts snapdragon = Device("QTI", "SM8650");
  const HostFacts otherSoc = Device("QTI", "SM8750");
  const HostFacts unisoc = Device("Spreadtrum", "SC9863A");
  const HostFacts noSoc = Device("", "");
  const HostFacts ios = Device("", "", HostPlatform::kIos);
  int reads = 0;

  struct Row {
    HostFacts host;
    std::string status;  // what the System API says ("" = ONNX model)
    std::string qnn, cpu, xnnpack, nnapi, coreml;
  };
  const std::string M = "unavailable/model_mismatch";
  const std::vector<Row> rows = {
      // ONNX model: qnn is a mismatch where it gets that far; the others as before.
      {snapdragon, "", M, "created", "created", "created", "unavailable/platform"},
      {ios, "", "unavailable/platform", "created", "created", "unavailable/platform", "created"},
      // QNN set: only qnn, and only on the SoC the binaries name, with the runtime there.
      {snapdragon, "ok", "created", M, M, M, M},
      {otherSoc, "ok", M, M, M, M, M},
      {unisoc, "ok", M, M, M, M, M},
      {noSoc, "ok", M, M, M, M, M},
      {ios, "ok", "unavailable/platform", M, M, M, M},
      {snapdragon, "library_missing", "unavailable/runtime_missing", M, M, M, M},
      {snapdragon, "symbol_missing", "unavailable/runtime_missing", M, M, M, M},
      {unisoc, "library_missing", M, M, M, M, M},  // not eligible: no library needed to say no
      {snapdragon, "mixed_soc", M, M, M, M, M},
      {snapdragon, "soc_not_in_binary_info", M, M, M, M, M},
      {snapdragon, "info_failed", M, M, M, M, M},
  };
  for (const Row& row : rows) {
    SetHostFactsForTesting(row.host);
    const ModelFacts model = row.status.empty() ? ModelFacts{} : QnnSet(row.status, "SM8650", &reads);
    const std::string label = row.host.soc_model + "/" + (row.status.empty() ? "onnx" : row.status);
    EXPECT_EQ(Cell("qnn", model), row.qnn) << label;
    EXPECT_EQ(Cell("cpu", model), row.cpu) << label;
    EXPECT_EQ(Cell("xnnpack", model), row.xnnpack) << label;
    EXPECT_EQ(Cell("nnapi", model), row.nnapi) << label;
    EXPECT_EQ(Cell("coreml", model), row.coreml) << label;
  }
  SetQnnLibrariesForTesting("", "");
}

TEST_F(ProviderLadderTest, TheBinariesAreReadOnlyWhenTheQnnRulesNeedThem) {
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  int reads = 0;
  SetHostFactsForTesting(Device("Spreadtrum", "SC9863A"));
  Cell("qnn", QnnSet("ok", "SM8650", &reads));
  Cell("cpu", QnnSet("ok", "SM8650", &reads));
  EXPECT_EQ(reads, 0);  // a device that cannot run QNN and a cpu attempt read nothing
  SetHostFactsForTesting(Device("QTI", "SM8650"));
  Cell("qnn", QnnSet("ok", "SM8650", &reads));
  EXPECT_EQ(reads, 1);
  SetQnnLibrariesForTesting("", "");
}

TEST_F(ProviderLadderTest, QnnPackWithCpuFallbackEndsAsInitFailed) {
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  SetHostFactsForTesting(Device("QTI", "SM8750"));
  int reads = 0;
  Recorder r;
  const auto res = r.Run("qnn\ncpu", EngineTraits(EngineKind::kSherpa, true, QnnSet("ok", "SM8650", &reads)));
  EXPECT_EQ(Outcomes(res), (V{"qnn:unavailable/model_mismatch", "cpu:unavailable/model_mismatch"}));
  EXPECT_TRUE(r.built.empty());
  EXPECT_FALSE(res.provider_failed);  // the last attempt was cpu: <MODULE>_INIT_FAILED
  EXPECT_NE(res.ReportJson().find("\"kind\":\"init_failed\""), std::string::npos);
  SetQnnLibrariesForTesting("", "");
}
