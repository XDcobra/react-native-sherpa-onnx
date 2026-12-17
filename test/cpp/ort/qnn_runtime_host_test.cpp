// Host tests for ort/QnnRuntime: the probe against a stub QNN backend library that fails at each
// stage, the ADSP_LIBRARY_PATH composition and the prepare call. No Qualcomm library is involved.
#include "common/SoNativeEnvLock.h"
#include "ort/QnnRuntime.h"
#include "ort/CoreMlConfig.h"
#include "image_mapped.h"
#include "qnn_runtime_test_utils.h"

#include <dlfcn.h>
#include <gtest/gtest.h>
#include <stdlib.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <string>
#include <thread>

#ifndef QNN_STUB_LIB
#error "QNN_STUB_LIB must be defined"
#endif

namespace {

using namespace sherpa_onnx;
using sherpa_onnx_test::ScopedQnnRuntime;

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
  void SetUp() override {
    SetQnnLibrariesForTesting("", "");
    if (const char* path = getenv("ADSP_LIBRARY_PATH")) old_path = path;
  }

  void TearDown() override {
    SetQnnLibrariesForTesting("", "");
    if (old_path) setenv("ADSP_LIBRARY_PATH", old_path->c_str(), 1);
    else unsetenv("ADSP_LIBRARY_PATH");
    unsetenv("QNN_STUB_MODE");
    SetQnnSimulation("", nullptr);
  }

  std::optional<std::string> old_path;
};

using namespace std::chrono_literals;

class NativeEnvLockDeathTest : public ::testing::Test {
 protected:
  void SetUp() override { GTEST_FLAG_SET(death_test_style, "threadsafe"); }
};

TEST_F(NativeEnvLockDeathTest, RejectsNestedRead) {
  EXPECT_DEATH_IF_SUPPORTED(
      {
        NativeEnvReadLock outer;
        NativeEnvReadLock inner(std::try_to_lock);
      },
      "Native environment lock: nested acquisition");
}

TEST_F(NativeEnvLockDeathTest, RejectsReadUnderWriter) {
  EXPECT_DEATH_IF_SUPPORTED(
      {
        NativeEnvWriteLock outer;
        NativeEnvReadLock inner(std::try_to_lock);
      },
      "Native environment lock: nested acquisition");
}

TEST_F(NativeEnvLockDeathTest, RejectsWriteUnderWriter) {
  EXPECT_DEATH_IF_SUPPORTED(
      {
        NativeEnvWriteLock outer;
        NativeEnvWriteLock inner(std::try_to_lock);
      },
      "Native environment lock: nested acquisition");
}

TEST_F(NativeEnvLockDeathTest, RejectsWriteUnderReader) {
  EXPECT_DEATH_IF_SUPPORTED(
      {
        NativeEnvReadLock outer;
        NativeEnvWriteLock inner(std::try_to_lock);
      },
      "Native environment lock: nested acquisition");
}

TEST_F(NativeEnvLockDeathTest, PinQnnEngineLibrariesRequiresCallerReadLock) {
  EXPECT_DEATH_IF_SUPPORTED(PinQnnEngineLibraries(nullptr),
                            "caller must hold a read lock");
  EXPECT_DEATH_IF_SUPPORTED(
      {
        NativeEnvWriteLock writer;
        PinQnnEngineLibraries(nullptr);
      },
      "caller must hold a read lock");
}

TEST(NativeEnvLock, IndependentCreatesCanOverlap) {
  std::future<void> second;
  {
    NativeEnvReadLock first;
    second = std::async(std::launch::async, [] {
      NativeEnvReadLock reader;
    });
    EXPECT_EQ(second.wait_for(5s), std::future_status::ready);
  }
  second.get();
}

TEST_F(QnnRuntimeProbeTest, PrepareWaitsForInFlightCreate) {
  ASSERT_TRUE(SetQnnRuntimeSimulation("ok"));
  std::promise<void> started;
  std::future<QnnPrepareResult> prepare;
  {
    NativeEnvReadLock create;
    prepare = std::async(std::launch::async, [&] {
      started.set_value();
      return PrepareQnnRuntime({});
    });
    started.get_future().wait();
    EXPECT_EQ(prepare.wait_for(100ms), std::future_status::timeout);
  }
  EXPECT_TRUE(prepare.get().simulated);
}

TEST_F(QnnRuntimeProbeTest, SimulatedPrepareExcludesProbeAndCreate) {
  ASSERT_TRUE(SetQnnRuntimeSimulation("ok"));
  std::promise<void> locked, release, probing;
  auto prepare = std::async(std::launch::async, [&] {
    onQnnPrepareLockedForTesting = [&] {
      locked.set_value();
      release.get_future().wait();
    };
    return PrepareQnnRuntime({});
  });
  const auto status = locked.get_future().wait_for(5s);
  if (status != std::future_status::ready) release.set_value();
  ASSERT_EQ(status, std::future_status::ready);
  // The hook runs before the library mutex, so only the environment lock can
  // keep a simulated probe (which never loads a library) out.
  NativeEnvReadLock create(std::try_to_lock);
  EXPECT_FALSE(create.owns_lock());
  auto probe = std::async(std::launch::async, [&] {
    probing.set_value();
    return ProbeQnnRuntime();
  });
  probing.get_future().wait();
  EXPECT_EQ(probe.wait_for(100ms), std::future_status::timeout);
  release.set_value();
  EXPECT_TRUE(prepare.get().simulated);
  EXPECT_TRUE(probe.get().simulated);
}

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
  o.skel_dir = std::filesystem::canonical(std::filesystem::temp_directory_path()).string();
  o.native_library_dir = "/data/lib";
  SetQnnLibrariesForTesting(QNN_STUB_LIB, "/nonexistent/libQnnSystem.so");
  QnnPrepareResult r = PrepareQnnRuntime(o);
  EXPECT_FALSE(r.ok);  // libQnnSystem.so is missing: a distinct reason, not ok
  EXPECT_EQ(r.reason, "system_library_missing");
  EXPECT_TRUE(r.backend_loaded);
  EXPECT_FALSE(r.system_loaded);
  EXPECT_EQ(std::string(getenv("ADSP_LIBRARY_PATH")), r.adsp_library_path);
  EXPECT_EQ(r.adsp_library_path.rfind(o.skel_dir + ";/data/lib;", 0), 0u);
  const std::string first = r.adsp_library_path;
  r = PrepareQnnRuntime(o);  // again: no second prepend
  EXPECT_EQ(r.adsp_library_path, first);
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  r = PrepareQnnRuntime(o);
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_TRUE(r.system_loaded);
}

TEST_F(QnnRuntimeProbeTest, PrepareWithoutTheLibraryReportsItAndStillSetsThePath) {
  unsetenv("ADSP_LIBRARY_PATH");
  QnnPrepareOptions o;
  SetQnnLibrariesForTesting("/nonexistent/libQnnHtp.so", "");
  const QnnPrepareResult r = PrepareQnnRuntime(o);
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.reason, "library_missing");
  EXPECT_FALSE(r.backend_loaded);
  EXPECT_FALSE(r.adsp_library_path.empty());
}

namespace fs = std::filesystem;

class QnnDirectoryTest : public QnnRuntimeProbeTest {
 protected:
  void SetUp() override {
    QnnRuntimeProbeTest::SetUp();
    std::string pattern = (fs::temp_directory_path() / "qnn_prepare_XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    dir = fs::canonical(pattern);
    options.lib_dir = dir.string();
    options.native_library_dir = "/native";
  }

  void TearDown() override {
    QnnRuntimeProbeTest::TearDown();
    if (!dir.empty()) fs::remove_all(dir);
  }

  fs::path dir;
  QnnPrepareOptions options;
};

TEST_F(QnnDirectoryTest, PinsBothAbsolutePathsAndRejectsSwitchBeforeChangingEnvironment) {
  fs::copy_file(QNN_STUB_LIB, dir / kQnnBackendLibrary);
  fs::copy_file(QNN_STUB_LIB, dir / kQnnSystemLibrary);
  setenv("ADSP_LIBRARY_PATH", ("/dsp;" + dir.string()).c_str(), 1);
  const auto first = PrepareQnnRuntime(options);
  ASSERT_TRUE(first.ok) << first.message;
  EXPECT_EQ(first.adsp_library_path, dir.string() + ";/native;/dsp");
  EXPECT_EQ(QnnBackendLibrary(), (dir / kQnnBackendLibrary).string());
  EXPECT_EQ(QnnSystemLibrary(), (dir / kQnnSystemLibrary).string());
  EXPECT_EQ(ProbeQnnRuntime().build_id, "v2.99.0.stub");
  options.lib_dir += "/";
  EXPECT_EQ(PrepareQnnRuntime(options).adsp_library_path, first.adsp_library_path);
  EXPECT_TRUE(PrepareQnnRuntime({}).ok);
  options.lib_dir = dir.parent_path().string();
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request");
  EXPECT_EQ(std::string(getenv("ADSP_LIBRARY_PATH")), first.adsp_library_path);
  EXPECT_EQ(QnnBackendLibrary(), (dir / kQnnBackendLibrary).string());
  EXPECT_EQ(QnnSystemLibrary(), (dir / kQnnSystemLibrary).string());
  EXPECT_TRUE(ProbeQnnRuntime().ok);
  std::string error;
  EXPECT_EQ(PinQnnLibrary(kQnnBackendLibrary, &error), nullptr);
  EXPECT_EQ(PinQnnLibrary(kQnnSystemLibrary, &error), nullptr);
}

TEST_F(QnnDirectoryTest, CanonicalizesBothDirectoriesAndDeduplicatesAliases) {
  const auto real = dir / "runtime";
  const auto alias = dir / "alias";
  const auto dsp = dir / "skel";
  fs::create_directory(real);
  fs::create_directory(dsp);
  fs::create_directory_symlink(real, alias);
  fs::create_directory_symlink(dsp, dir / "dsp");
  ScopedQnnRuntime::Install(real);
  setenv("ADSP_LIBRARY_PATH", ("/system;" + (dir / "dsp").string() + ";/dsp").c_str(), 1);
  options.skel_dir = (dir / "dsp").string();
  for (const auto& path : {alias.string(), dir.string() + "//runtime", dir.string() + "/./runtime",
                           real.string()}) {
    options.lib_dir = path;
    const auto result = PrepareQnnRuntime(options);
    ASSERT_TRUE(result.ok) << path << " " << result.message;
    EXPECT_EQ(result.adsp_library_path, dsp.string() + ";/native;/system;/dsp");
    EXPECT_EQ(QnnBackendLibrary(), (real / kQnnBackendLibrary).string());
    EXPECT_EQ(QnnSystemLibrary(), (real / kQnnSystemLibrary).string());
    options.skel_dir = dir.string() + "//./skel";
  }
}

TEST_F(QnnDirectoryTest, SkelOnlyKeepsOneCanonicalEntryInItsExistingPosition) {
  const auto alias = dir / "alias";
  fs::create_directory_symlink(dir, alias);
  const std::string existing = "/system;" + alias.string() + ";/dsp;" + dir.string();
  setenv("ADSP_LIBRARY_PATH", existing.c_str(), 1);
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  QnnPrepareOptions request;
  request.skel_dir = alias.string();
  const auto result = PrepareQnnRuntime(request);
  ASSERT_TRUE(result.ok) << result.message;
  EXPECT_EQ(result.adsp_library_path, "/system;" + dir.string() + ";/dsp");
}

TEST_F(QnnDirectoryTest, RejectsAnAdspSeparatorInASymlinkTarget) {
  fs::create_directory(dir / "a;b");
  fs::create_directory_symlink(dir / "a;b", dir / "alias");
  options.lib_dir = (dir / "alias").string();
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request");
  EXPECT_EQ(QnnBackendLibrary(), kQnnBackendLibrary);
}

TEST_F(QnnDirectoryTest, SearchOnlyDirectoryAllowsLoadingKnownFiles) {
  ScopedQnnRuntime::Install(dir);
  fs::permissions(dir, fs::perms::owner_exec);
  const auto prepared = PrepareQnnRuntime(options);
  fs::permissions(dir, fs::perms::owner_all);
  EXPECT_TRUE(prepared.ok) << prepared.message;
  EXPECT_TRUE(ProbeQnnRuntime().ok);
}

TEST_F(QnnDirectoryTest, PinnedDirectoryMayDisappearBeforeAnIdempotentPrepare) {
  ScopedQnnRuntime::Install(dir);
  const auto first = PrepareQnnRuntime(options);
  ASSERT_TRUE(first.ok) << first.message;
  fs::remove_all(dir);
  for (const auto& request : {options, QnnPrepareOptions{}}) {
    const auto again = PrepareQnnRuntime(request);
    EXPECT_TRUE(again.ok) << again.message;
    EXPECT_EQ(again.adsp_library_path, first.adsp_library_path);
    EXPECT_TRUE(again.backend_loaded && again.system_loaded);
  }
  EXPECT_TRUE(ProbeQnnRuntime().ok);
}

TEST_F(QnnDirectoryTest, SwitchingAnUnpinnedSetDropsItsSeparateSkelAndPreservesOtherEntries) {
  const auto other = dir / "other";
  const auto skel = dir / "skel";
  fs::create_directory(other);
  fs::create_directory(skel);
  setenv("ADSP_LIBRARY_PATH", "/system;/dsp", 1);
  options.skel_dir = skel.string();
  const auto failed = PrepareQnnRuntime(options);
  EXPECT_EQ(failed.reason, "library_missing");
  EXPECT_EQ(failed.adsp_library_path, skel.string() + ";/native;/system;/dsp");
  options.lib_dir = other.string();
  options.skel_dir.clear();
  ScopedQnnRuntime::Install(other);
  const auto switched = PrepareQnnRuntime(options);
  ASSERT_TRUE(switched.ok) << switched.message;
  EXPECT_EQ(switched.adsp_library_path, other.string() + ";/native;/system;/dsp");
}

TEST_F(QnnDirectoryTest, ConcurrentPrepareDuringProbeReportsSelectionChangeAndRetries) {
  ScopedQnnRuntime runtime;
  runtime.PrepareBeforeNextPin(runtime.Install(dir));
  const auto stale = ProbeQnnRuntime();
  ASSERT_TRUE(runtime.prepared.ok) << runtime.prepared.message;
  EXPECT_EQ(stale.reason, "library_missing");
  EXPECT_EQ(stale.message.find("qnn_selection_changed:"), 0u);
  EXPECT_EQ(ProbeQnnRuntime().build_id, "v2.99.0.stub");
}

TEST_F(QnnDirectoryTest, ConcurrentPreparesCanSelectOnlyOneSet) {
  const fs::path other = dir / "other";
  fs::create_directory(other);
  for (const auto& root : {dir, other}) {
    fs::copy_file(QNN_STUB_LIB, root / kQnnBackendLibrary);
    fs::copy_file(QNN_STUB_LIB, root / kQnnSystemLibrary);
  }
  auto second = options;
  second.lib_dir = other.string();
  QnnPrepareResult a, b;
  std::thread worker([&] { a = PrepareQnnRuntime(options); });
  b = PrepareQnnRuntime(second);
  worker.join();
  ASSERT_NE(a.ok, b.ok);
  EXPECT_EQ((a.ok ? b : a).reason, "invalid_request");
  const auto& chosen = a.ok ? dir : other;
  EXPECT_EQ(QnnBackendLibrary(), (chosen / kQnnBackendLibrary).string());
  EXPECT_EQ(QnnSystemLibrary(), (chosen / kQnnSystemLibrary).string());
  EXPECT_EQ(std::string(getenv("ADSP_LIBRARY_PATH")), (a.ok ? a : b).adsp_library_path);
}

TEST_F(QnnDirectoryTest, MissingOrInvalidImagesNeverFallBackAndPartialPinsCanBeRetried) {
  const auto retry_dir = dir / "retry";
  fs::create_directory(retry_dir);
  auto empty = options;
  empty.lib_dir = retry_dir.string();
  EXPECT_EQ(PrepareQnnRuntime(empty).reason, "library_missing");
  const auto next = PrepareQnnRuntime(options);
  EXPECT_EQ(next.reason, "library_missing");
  EXPECT_EQ(next.adsp_library_path.find(retry_dir.string()), std::string::npos);
  EXPECT_NE(ProbeQnnRuntime().message.find((dir / kQnnBackendLibrary).string()), std::string::npos);
  std::ofstream(dir / kQnnBackendLibrary) << "invalid image";
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "library_missing");
  fs::copy_file(QNN_STUB_LIB, dir / kQnnBackendLibrary, fs::copy_options::overwrite_existing);
  const auto partial = PrepareQnnRuntime(options);
  EXPECT_EQ(partial.reason, "system_library_missing") << partial.message;
  EXPECT_NE(partial.message.find((dir / kQnnSystemLibrary).string()), std::string::npos);
  auto other = options;
  other.lib_dir = dir.parent_path().string();
  EXPECT_EQ(PrepareQnnRuntime(other).reason, "invalid_request");
  fs::copy_file(QNN_STUB_LIB, dir / kQnnSystemLibrary);
  options.skel_dir = dir.parent_path().string();
  const auto retry = PrepareQnnRuntime(options);
  ASSERT_TRUE(retry.ok) << retry.message;
  EXPECT_EQ(retry.adsp_library_path.find(options.skel_dir + ";"), 0u);
}

TEST_F(QnnDirectoryTest, RefusesInvalidDirectoriesAndPreservesTheDefaultSelection) {
  EXPECT_EQ(QnnBackendLibrary(), kQnnBackendLibrary);
  EXPECT_EQ(QnnSystemLibrary(), kQnnSystemLibrary);
  for (const std::string& path : {std::string("relative"), dir.string() + "/..",
                                  dir.string() + "/missing", std::string(QNN_STUB_LIB)}) {
    options.lib_dir = path;
    EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request") << path;
  }
  EXPECT_EQ(QnnBackendLibrary(), kQnnBackendLibrary);
  EXPECT_EQ(QnnSystemLibrary(), kQnnSystemLibrary);
}

TEST_F(QnnDirectoryTest, PriorSystemLoadPreventsSwitchingToAnAppDirectory) {
  SetQnnLibrariesForTesting("", QNN_STUB_LIB);
  std::string error;
  ASSERT_NE(PinQnnLibrary(QnnSystemLibrary(), &error), nullptr) << error;
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request");
}

TEST_F(QnnDirectoryTest, SimulationValidatesAndSelectsWithoutPinningOrChangingTheEnvironment) {
  ASSERT_TRUE(SetQnnRuntimeSimulation("ok"));
  setenv("ADSP_LIBRARY_PATH", "/unchanged", 1);
  options.lib_dir = (dir / "missing").string();
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request");
  EXPECT_EQ(QnnBackendLibrary(), kQnnBackendLibrary);
  options = ScopedQnnRuntime::Install(dir);
  const auto result = PrepareQnnRuntime(options);
  ASSERT_TRUE(result.ok) << result.message;
  EXPECT_TRUE(result.simulated);
  EXPECT_NE(result.ToJson().find("\"simulated\":true"), std::string::npos);
  EXPECT_EQ(QnnBackendLibrary(), (dir / kQnnBackendLibrary).string());
  EXPECT_EQ(QnnSystemLibrary(), (dir / kQnnSystemLibrary).string());
  EXPECT_FALSE(sherpa_onnx_test::IsImageMapped(dir / kQnnBackendLibrary));
  EXPECT_FALSE(sherpa_onnx_test::IsImageMapped(dir / kQnnSystemLibrary));
  EXPECT_STREQ(getenv("ADSP_LIBRARY_PATH"), "/unchanged");
  // Engine creation remains real under simulation and pins the selected paths.
  std::string error;
  {
    NativeEnvReadLock environment;
    ASSERT_TRUE(PinQnnEngineLibraries(&error)) << error;
  }
  EXPECT_TRUE(sherpa_onnx_test::IsImageMapped(dir / kQnnBackendLibrary));
  EXPECT_TRUE(sherpa_onnx_test::IsImageMapped(dir / kQnnSystemLibrary));
  options.lib_dir = dir.parent_path().string();
  EXPECT_EQ(PrepareQnnRuntime(options).reason, "invalid_request");
  EXPECT_STREQ(getenv("ADSP_LIBRARY_PATH"), "/unchanged");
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
