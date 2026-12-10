// Fails every test of an executable that links libsherpa-onnx-c-api when that library reports a
// version other than third_party/sherpa-onnx (the headers the tests include): a skewed header and
// library crash or misbehave in ways that look like test failures. The commit and patches of the
// library are verified at configure time (BUILD_INFO.txt, test/cpp/CMakeLists.txt); this is the
// cheap run-time check that the binary in use is the one that was verified. A failure here is a
// failure (non-zero exit), never a skip: a skipped test must not look like a passing one.
#include <cstring>
#include <string>

#include <gtest/gtest.h>

#include "sherpa-onnx/c-api/c-api.h"

#ifndef SHERPA_ONNX_EXPECTED_VERSION
#define SHERPA_ONNX_EXPECTED_VERSION ""
#endif

namespace {

class SherpaLibGuard : public ::testing::Environment {
 public:
  void SetUp() override {
    const std::string expected = SHERPA_ONNX_EXPECTED_VERSION;
    const char* got = SherpaOnnxGetVersionStr();
    const std::string actual = got != nullptr ? got : "";
    if (expected.empty() || actual.empty()) {
      GTEST_FAIL() << "cannot verify libsherpa-onnx-c-api: expected version '" << expected
                   << "' (version.cc of third_party/sherpa-onnx), library version '" << actual << "'.";
    }
    if (expected != actual) {
      GTEST_FAIL() << "libsherpa-onnx-c-api reports version " << actual
                   << " but third_party/sherpa-onnx is " << expected
                   << ". Rebuild it with third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh "
                      "and point SHERPA_ONNX_HOST_LIBDIR at <out-dir>/lib.";
    }
  }
};

[[maybe_unused]] ::testing::Environment* const kSherpaLibGuard =
    ::testing::AddGlobalTestEnvironment(new SherpaLibGuard);

}  // namespace
