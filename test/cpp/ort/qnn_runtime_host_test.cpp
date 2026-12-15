// Host tests for ort/QnnRuntime: the probe against a stub QNN backend library that fails at each
// stage, the ADSP_LIBRARY_PATH composition and the prepare call. No Qualcomm library is involved.
#include "ort/QnnRuntime.h"
#include "ort/CoreMlConfig.h"
#include "image_mapped.h"

#include <dlfcn.h>
#include <gtest/gtest.h>
#include <stdlib.h>
#include <unistd.h>

#include <filesystem>
#include <string>

#ifndef QNN_STUB_LIB
#error "QNN_STUB_LIB must be defined"
#endif

namespace {

using namespace sherpa_onnx;

QnnRuntimeOptions StubOptions() {
  QnnRuntimeOptions o;
  o.backend_library = QNN_STUB_LIB;
  return o;
}

void Counters(int* out) {
  void* h = dlopen(QNN_STUB_LIB, RTLD_NOW);
  ASSERT_NE(h, nullptr);
  auto fn = reinterpret_cast<void (*)(int*)>(dlsym(h, "qnn_stub_counters"));
  ASSERT_NE(fn, nullptr);
  fn(out);
}

class QnnRuntimeProbeTest : public ::testing::Test {
 protected:
  void TearDown() override {
    unsetenv("QNN_STUB_MODE");
    SetQnnSimulation("", nullptr);
  }
};

TEST_F(QnnRuntimeProbeTest, MissingLibraryIsAResult) {
  QnnRuntimeOptions o;
  o.backend_library = "/nonexistent/libQnnHtp.so";
  const QnnRuntimeProbe p = ProbeQnnRuntime(o);
  EXPECT_FALSE(p.ok);
  EXPECT_EQ(p.reason, "library_missing");
  EXPECT_NE(p.ToJson().find("\"reason\":\"library_missing\""), std::string::npos);
}

TEST_F(QnnRuntimeProbeTest, LibraryWithoutTheEntryPointIsSymbolMissing) {
  QnnRuntimeOptions o;
#ifdef __APPLE__
  o.backend_library = "/usr/lib/libSystem.B.dylib";
#else
  o.backend_library = "libm.so.6";
#endif
  const QnnRuntimeProbe p = ProbeQnnRuntime(o);
  EXPECT_EQ(p.reason, "symbol_missing");
  // The loader's own words follow the library name.
  EXPECT_NE(p.message.find("QnnInterface_getProviders ("), std::string::npos) << p.message;
}

TEST_F(QnnRuntimeProbeTest, WorkingBackendIsOkAndFreedAgain) {
  int before[4];
  Counters(before);
  setenv("QNN_STUB_MODE", "none", 1);
  const QnnRuntimeProbe p = ProbeQnnRuntime(StubOptions());
  EXPECT_TRUE(p.ok) << p.message;
  EXPECT_EQ(p.reason, "ok");
  EXPECT_EQ(p.build_id, "v2.99.0.stub");
  int after[4];
  Counters(after);
  EXPECT_EQ(after[0] - before[0], 1);  // backend created
  EXPECT_EQ(after[1] - before[1], 1);  // and freed
  EXPECT_EQ(after[2] - before[2], 1);  // device created
  EXPECT_EQ(after[3] - before[3], 1);  // and freed
}

TEST_F(QnnRuntimeProbeTest, EveryStageFailsWithItsReason) {
  struct Case { const char* mode; const char* reason; } cases[] = {
      {"no_providers", "no_provider"},
      {"old_api", "no_provider"},
      {"no_functions", "no_provider"},
      {"backend", "backend_create_failed"},
      {"device", "device_create_failed"},
  };
  for (const auto& c : cases) {
    setenv("QNN_STUB_MODE", c.mode, 1);
    const QnnRuntimeProbe p = ProbeQnnRuntime(StubOptions());
    EXPECT_FALSE(p.ok) << c.mode;
    EXPECT_EQ(p.reason, c.reason) << c.mode;
    EXPECT_FALSE(p.message.empty()) << c.mode;
  }
}

TEST_F(QnnRuntimeProbeTest, DeviceFailureFreesTheBackendAndNamesTheSkelCause) {
  int before[4];
  Counters(before);
  setenv("QNN_STUB_MODE", "device", 1);
  const QnnRuntimeProbe p = ProbeQnnRuntime(StubOptions());
  int after[4];
  Counters(after);
  EXPECT_EQ(after[0] - before[0], 1);
  EXPECT_EQ(after[1] - before[1], 1);  // freed although the device failed
  EXPECT_NE(p.message.find("1008"), std::string::npos);
  EXPECT_NE(p.message.find("ADSP_LIBRARY_PATH"), std::string::npos);
}

TEST_F(QnnRuntimeProbeTest, SimulationAnswersWithoutTouchingALibrary) {
  QnnRuntimeOptions o;
  o.backend_library = "/nonexistent/libQnnHtp.so";
  ASSERT_TRUE(SetQnnRuntimeSimulation("ok"));
  QnnRuntimeProbe p = ProbeQnnRuntime(o);
  EXPECT_TRUE(p.ok);
  EXPECT_TRUE(p.simulated);
  ASSERT_TRUE(SetQnnRuntimeSimulation("device_create_failed"));
  p = ProbeQnnRuntime(o);
  EXPECT_FALSE(p.ok);
  EXPECT_EQ(p.reason, "device_create_failed");
  EXPECT_TRUE(p.simulated);
  SetQnnRuntimeSimulation("");
  EXPECT_EQ(ProbeQnnRuntime(o).reason, "library_missing");
}

// ONNX Runtime's QNN EP dlcloses libQnnHtp.so once more than it opened it when its interface check
// fails. A library the SDK loaded first is pinned (RTLD_NODELETE), so it stays mapped through that:
// the one dlopen of the pin plus one dlclose is exactly "the EP closes once more", and without the
// flag that close unloads the image.
TEST_F(QnnRuntimeProbeTest, PinnedLibrarySurvivesAnExtraDlclose) {
#ifdef __APPLE__
  // dyld does not honour RTLD_NODELETE (a plain dlopen with the flag, then one dlclose, unloads the
  // image: checked), so this cannot tell a pinned library from an unpinned one here. The device
  // loaders (bionic, glibc) honour it, and only they matter for the QNN libraries.
  GTEST_SKIP() << "dyld unloads RTLD_NODELETE images on dlclose";
#endif
  // A copy of the stub no other test in this process has opened.
  const std::filesystem::path copy =
      std::filesystem::temp_directory_path() / ("qnn_pin_survives_" + std::to_string(getpid()) + ".stub");
  std::filesystem::copy_file(QNN_STUB_LIB, copy, std::filesystem::copy_options::overwrite_existing);
  std::string error;
  void* pinned = PinQnnLibrary(copy.string(), &error);
  ASSERT_NE(pinned, nullptr) << error;
  ASSERT_TRUE(sherpa_onnx_test::IsImageMapped(copy));
  dlclose(pinned);  // the extra close of the EP
  EXPECT_TRUE(sherpa_onnx_test::IsImageMapped(copy)) << "the pinned library was unloaded";
  std::filesystem::remove(copy);
}

TEST(QnnAdspPath, PrependsAndKeepsTheSystemEntries) {
  EXPECT_EQ(ComposeAdspLibraryPath("/data/skel", "/data/app/lib/arm64", "/vendor/lib/rfsa/adsp;/dsp"),
            "/data/skel;/data/app/lib/arm64;/vendor/lib/rfsa/adsp;/dsp");
}

TEST(QnnAdspPath, IsIdempotent) {
  const std::string once = ComposeAdspLibraryPath("/data/skel", "/lib", "/dsp");
  EXPECT_EQ(ComposeAdspLibraryPath("/data/skel", "/lib", once.c_str()), once);
}

TEST(QnnAdspPath, UsesTheAndroidDefaultsWhenUnset) {
  const std::string p = ComposeAdspLibraryPath("", "/lib", nullptr);
  EXPECT_EQ(p, "/lib;/odm/lib/rfsa/adsp;/vendor/lib/rfsa/adsp;/system/lib/rfsa/adsp;/system/vendor/lib/rfsa/adsp;/dsp");
  EXPECT_EQ(ComposeAdspLibraryPath("", "", ""), "/odm/lib/rfsa/adsp;/vendor/lib/rfsa/adsp;/system/lib/rfsa/adsp;/system/vendor/lib/rfsa/adsp;/dsp");
}

TEST(QnnAdspPath, SkipsEmptyEntries) {
  EXPECT_EQ(ComposeAdspLibraryPath("", "", ";/dsp;;"), "/dsp");
}

TEST_F(QnnRuntimeProbeTest, PrepareSetsTheEnvironmentOnceAndLoadsTheLibrary) {
  unsetenv("ADSP_LIBRARY_PATH");
  QnnPrepareOptions o;
  o.skel_dir = "/data/skel";
  o.native_library_dir = "/data/lib";
  o.backend_library = QNN_STUB_LIB;
  o.system_library = "/nonexistent/libQnnSystem.so";
  QnnPrepareResult r = PrepareQnnRuntime(o);
  EXPECT_FALSE(r.ok);  // libQnnSystem.so is missing: a distinct reason, not ok
  EXPECT_EQ(r.reason, "system_library_missing");
  EXPECT_TRUE(r.backend_loaded);
  EXPECT_FALSE(r.system_loaded);
  EXPECT_EQ(std::string(getenv("ADSP_LIBRARY_PATH")), r.adsp_library_path);
  EXPECT_EQ(r.adsp_library_path.rfind("/data/skel;/data/lib;", 0), 0u);
  const std::string first = r.adsp_library_path;
  r = PrepareQnnRuntime(o);  // again: no second prepend
  EXPECT_EQ(r.adsp_library_path, first);
  o.system_library = QNN_STUB_LIB;  // any loadable library stands in for libQnnSystem.so
  r = PrepareQnnRuntime(o);
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_TRUE(r.system_loaded);
}

TEST_F(QnnRuntimeProbeTest, PrepareWithoutTheLibraryReportsItAndStillSetsThePath) {
  unsetenv("ADSP_LIBRARY_PATH");
  QnnPrepareOptions o;
  o.backend_library = "/nonexistent/libQnnHtp.so";
  const QnnPrepareResult r = PrepareQnnRuntime(o);
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.reason, "library_missing");
  EXPECT_FALSE(r.backend_loaded);
  EXPECT_FALSE(r.adsp_library_path.empty());
}

TEST_F(QnnRuntimeProbeTest, PrepareSimulation) {
  ASSERT_TRUE(SetQnnRuntimeSimulation("ok"));
  const QnnPrepareResult r = PrepareQnnRuntime(QnnPrepareOptions{});
  EXPECT_TRUE(r.ok);
  EXPECT_TRUE(r.simulated);
  EXPECT_NE(r.ToJson().find("\"simulated\":true"), std::string::npos);
}

TEST_F(QnnRuntimeProbeTest, SimulatedPrepareFailuresReportTheirReason) {
  const struct {
    const char* reason;
    bool backend_loaded;
    const char* probe_reason;
  } cases[] = {
      {"library_missing", false, "library_missing"},
      {"system_library_missing", true, "ok"},
      {"adsp_path_failed", false, "ok"},
  };
  const bool already_prepared = QnnRuntimePrepared();
  for (const auto& c : cases) {
    SCOPED_TRACE(c.reason);
    std::string error;
    ASSERT_TRUE(SetQnnSimulation(std::string("runtime=") + c.reason, &error)) << error;
    const QnnPrepareResult r = PrepareQnnRuntime({});
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.reason, c.reason);
    EXPECT_TRUE(r.simulated);
    EXPECT_EQ(r.backend_loaded, c.backend_loaded);
    EXPECT_FALSE(r.system_loaded);
    EXPECT_EQ(QnnRuntimePrepared(), already_prepared);

    const QnnRuntimeProbe p = ProbeQnnRuntime();
    EXPECT_EQ(p.ok, std::string_view(c.probe_reason) == "ok");
    EXPECT_EQ(p.reason, c.probe_reason);
    EXPECT_TRUE(p.simulated);
  }
}

TEST_F(QnnRuntimeProbeTest, SimulatedProbeFailuresAllowPrepareToSucceed) {
  for (const char* reason : {"symbol_missing", "no_provider", "backend_create_failed",
                             "device_create_failed"}) {
    SCOPED_TRACE(reason);
    std::string error;
    ASSERT_TRUE(SetQnnSimulation(std::string("runtime=") + reason, &error)) << error;
    const QnnPrepareResult r = PrepareQnnRuntime({});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.reason, "ok");
    EXPECT_TRUE(r.simulated);
    EXPECT_TRUE(r.backend_loaded);
    EXPECT_TRUE(r.system_loaded);
    EXPECT_TRUE(QnnRuntimePrepared());

    const QnnRuntimeProbe p = ProbeQnnRuntime();
    EXPECT_FALSE(p.ok);
    EXPECT_EQ(p.reason, reason);
    EXPECT_TRUE(p.simulated);
  }
}

}  // namespace

// ---- The SoC table, the device facts and the device simulation ---------------------------------

TEST(QnnSocTable, OneEntryPerSocWithIdAndArch) {
  std::size_t n = 0;
  const QnnSoc* t = QnnSocTable(&n);
  ASSERT_EQ(n, 10u);
  for (std::size_t i = 0; i < n; ++i) {
    EXPECT_EQ(FindQnnSocById(t[i].id), &t[i]);
    EXPECT_EQ(FindQnnSocByName(t[i].name), &t[i]);
    EXPECT_EQ(t[i].htp_arch[0], 'V');
  }
  EXPECT_STREQ(FindQnnSocByName("SM8650")->htp_arch, "V75");
  EXPECT_EQ(FindQnnSocById(57)->name, std::string("SM8650"));
  EXPECT_EQ(FindQnnSocByName("SM8150"), nullptr);
}

TEST(QnnSocTable, NormalizesDeviceModels) {
  EXPECT_EQ(NormalizeQnnSocModel("SM8650"), "SM8650");
  EXPECT_EQ(NormalizeQnnSocModel(" sm8550-ab "), "SM8550");
  EXPECT_EQ(NormalizeQnnSocModel("SM8750P"), "SM8750");
  EXPECT_EQ(NormalizeQnnSocModel("QCS9100"), "QCS9100");
  EXPECT_EQ(NormalizeQnnSocModel("SA8295P"), "SA8295");
  for (const char* v : {"SC9863A", "MT6789", "Tensor G3", "exynos2400", "", "SM86", "SM8650-", "SM8650-ABCD"}) {
    EXPECT_EQ(NormalizeQnnSocModel(v), "") << v;
  }
}

TEST(QnnSocTable, QualcommManufacturerAndDeviceSoc) {
  EXPECT_TRUE(IsQualcommSocManufacturer("QTI"));
  EXPECT_TRUE(IsQualcommSocManufacturer(" qti "));
  EXPECT_TRUE(IsQualcommSocManufacturer("Qualcomm Technologies"));
  EXPECT_FALSE(IsQualcommSocManufacturer("Spreadtrum"));
  EXPECT_FALSE(IsQualcommSocManufacturer(""));
  EXPECT_EQ(QnnSocOfDevice("QTI", "sm8650"), "SM8650");
  EXPECT_EQ(QnnSocOfDevice("QTI", "SM8150"), "");     // a Qualcomm part outside the table
  EXPECT_EQ(QnnSocOfDevice("Mediatek", "SM8650"), "");  // not Qualcomm
}

namespace {
struct HostFactsScope {
  explicit HostFactsScope(const HostFacts& f) { SetHostFactsForTesting(f); }
  ~HostFactsScope() {
    ClearHostFactsForTesting();
    std::string e;
    SetQnnSimulation("", &e);
  }
};
HostFacts AndroidFacts(int api, const char* man, const char* model) {
  HostFacts f;
  f.platform = HostPlatform::kAndroid;
  f.android_api = api;
  f.soc_manufacturer = man;
  f.soc_model = model;
  return f;
}
}  // namespace

TEST(QnnDeviceFacts, SocIsDerivedFromTheRawValues) {
  HostFactsScope scope(AndroidFacts(34, "QTI", "SM8650"));
  EXPECT_EQ(CurrentHostFacts().soc, "SM8650");
  EXPECT_EQ(QnnDeviceFactsJson(),
            "{\"platform\":\"android\",\"androidApi\":34,\"socManufacturer\":\"QTI\",\"socModel\":\"SM8650\","
            "\"soc\":\"SM8650\",\"htpArch\":\"V75\",\"isQualcomm\":true,\"reason\":\"ok\",\"simulated\":false}");
}

TEST(QnnDeviceFacts, AnotherMakerHasNoSoc) {
  HostFactsScope scope(AndroidFacts(33, "Spreadtrum", "SC9863A"));
  EXPECT_EQ(CurrentHostFacts().soc, "");
  EXPECT_EQ(QnnDeviceFactsJson(),
            "{\"platform\":\"android\",\"androidApi\":33,\"socManufacturer\":\"Spreadtrum\",\"socModel\":\"SC9863A\","
            "\"soc\":null,\"htpArch\":null,\"isQualcomm\":false,\"reason\":\"not_qualcomm\",\"simulated\":false}");
}

TEST(QnnDeviceFacts, SimulationLaysOverTheRealValues) {
  HostFactsScope scope(AndroidFacts(31, "Spreadtrum", "SC9863A"));
  std::string error;
  ASSERT_TRUE(SetQnnSimulation("soc=SM8650;manufacturer=QTI;api=34;runtime=ok", &error)) << error;
  const HostFacts f = CurrentHostFacts();
  EXPECT_TRUE(f.simulated);
  EXPECT_EQ(f.android_api, 34);
  EXPECT_EQ(f.soc, "SM8650");
  EXPECT_EQ(QnnSimulationSpec(), "soc=SM8650;manufacturer=QTI;api=34;runtime=ok");
  EXPECT_TRUE(ProbeQnnRuntime().simulated);  // the runtime part too
}

TEST(QnnDeviceFacts, SimulationKeepsAbsentKeysAndHidesSocBelowApi31) {
  HostFactsScope scope(AndroidFacts(33, "Mediatek", "MT6789"));
  std::string error;
  ASSERT_TRUE(SetQnnSimulation("soc=SM8450", &error));
  EXPECT_EQ(CurrentHostFacts().soc_manufacturer, "Mediatek");
  EXPECT_EQ(CurrentHostFacts().soc_model, "SM8450");
  EXPECT_EQ(CurrentHostFacts().soc, "");  // Mediatek is no Qualcomm maker
  ASSERT_TRUE(SetQnnSimulation("api=30", &error));
  EXPECT_EQ(CurrentHostFacts().android_api, 30);
  EXPECT_EQ(CurrentHostFacts().soc_model, "");
  EXPECT_EQ(CurrentHostFacts().soc_manufacturer, "");
  ASSERT_TRUE(SetQnnSimulation("", &error));
  EXPECT_FALSE(CurrentHostFacts().simulated);
  EXPECT_EQ(CurrentHostFacts().soc_model, "MT6789");
  EXPECT_EQ(QnnSimulationSpec(), "");
}

TEST(QnnDeviceFacts, SimulationRefusesBadSpecsAndKeepsTheOldOne) {
  HostFactsScope scope(AndroidFacts(34, "QTI", "SM8650"));
  std::string error;
  ASSERT_TRUE(SetQnnSimulation("soc=SM8750;runtime=device_create_failed", &error));
  for (const char* bad : {"soc", "api=x", "runtime=maybe", "runtime=", "color=red", "soc=SM;86", "api=0"}) {
    EXPECT_FALSE(SetQnnSimulation(bad, &error)) << bad;
    EXPECT_FALSE(error.empty()) << bad;
  }
  EXPECT_FALSE(SetQnnRuntimeSimulation("maybe"));
  EXPECT_EQ(QnnSimulationSpec(), "soc=SM8750;runtime=device_create_failed");
}
