// Skips every test of an executable that links libsherpa-onnx-c-api when that library was built
// from another commit than third_party/sherpa-onnx (the headers the tests include): a skewed
// header and library crash or misbehave in ways that look like test failures.
#include <algorithm>
#include <cstring>
#include <string>

#include <gtest/gtest.h>

#include "sherpa-onnx/c-api/c-api.h"

#ifndef SHERPA_ONNX_EXPECTED_GIT_SHA1
#define SHERPA_ONNX_EXPECTED_GIT_SHA1 ""
#endif

namespace {

class SherpaLibGuard : public ::testing::Environment {
 public:
  void SetUp() override {
    const std::string expected = SHERPA_ONNX_EXPECTED_GIT_SHA1;
    const char* got = SherpaOnnxGetGitSha1();
    const std::string actual = got != nullptr ? got : "";
    if (expected.empty() || actual.empty()) return;  // cannot compare
    // The library may carry an abbreviated hash.
    const size_t n = std::min(expected.size(), actual.size());
    if (n >= 7 && expected.compare(0, n, actual, 0, n) == 0) return;
    GTEST_SKIP() << "libsherpa-onnx-c-api is built from commit " << actual
                 << " but third_party/sherpa-onnx is at " << expected
                 << ". Rebuild the library from the submodule (with patches/) and point "
                    "SHERPA_ONNX_HOST_LIBDIR at it.";
  }
};

[[maybe_unused]] ::testing::Environment* const kSherpaLibGuard =
    ::testing::AddGlobalTestEnvironment(new SherpaLibGuard);

}  // namespace
