// Host tests for ort/QnnRuntime: the probe against a stub QNN backend library that fails at each
// stage, the ADSP_LIBRARY_PATH composition and the prepare call. No Qualcomm library is involved.
#include "ort/QnnRuntime.h"

#include <dlfcn.h>
#include <gtest/gtest.h>
#include <stdlib.h>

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
    SetQnnRuntimeSimulation("");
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
  EXPECT_EQ(ProbeQnnRuntime(o).reason, "symbol_missing");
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

}  // namespace
