// Fails every test of an executable that links libsherpa-onnx-c-api when that library reports another
// version, git sha1 or git date than the version.cc of third_party/sherpa-onnx (the headers the tests
// include). This catches a library of another sherpa-onnx commit that is loaded in place of the
// verified one (a stale dylib on the search path, another SHERPA_ONNX_HOST_LIBDIR). It does not
// verify the patches; test/cpp/cmake/verify_sherpa_host_lib.cmake does that from BUILD_INFO.txt, at
// configure time and as the ctest fixture sherpa_host_lib_verify. A failure here is a failure
// (non-zero exit), never a skip: a skipped test must not look like a passing one.
#include <string>

#include <gtest/gtest.h>

#include "sherpa-onnx/c-api/c-api.h"

#ifndef SHERPA_ONNX_EXPECTED_VERSION
#define SHERPA_ONNX_EXPECTED_VERSION ""
#endif
#ifndef SHERPA_ONNX_EXPECTED_GIT_SHA1
#define SHERPA_ONNX_EXPECTED_GIT_SHA1 ""
#endif
#ifndef SHERPA_ONNX_EXPECTED_GIT_DATE
#define SHERPA_ONNX_EXPECTED_GIT_DATE ""
#endif

namespace {

std::string OrEmpty(const char* s) { return s != nullptr ? s : ""; }

class SherpaLibGuard : public ::testing::Environment {
 public:
  void SetUp() override {
    struct Item {
      const char* what;
      std::string expected;
      std::string actual;
    };
    const Item items[] = {
        {"version", SHERPA_ONNX_EXPECTED_VERSION, OrEmpty(SherpaOnnxGetVersionStr())},
        {"git sha1", SHERPA_ONNX_EXPECTED_GIT_SHA1, OrEmpty(SherpaOnnxGetGitSha1())},
        {"git date", SHERPA_ONNX_EXPECTED_GIT_DATE, OrEmpty(SherpaOnnxGetGitDate())},
    };
    for (const Item& it : items) {
      if (it.expected.empty() || it.actual.empty()) {
        GTEST_FAIL() << "cannot verify libsherpa-onnx-c-api: expected " << it.what << " '"
                     << it.expected << "' (version.cc of third_party/sherpa-onnx), library "
                     << it.what << " '" << it.actual << "'.";
      }
      if (it.expected != it.actual) {
        GTEST_FAIL() << "libsherpa-onnx-c-api reports " << it.what << " '" << it.actual
                     << "' but third_party/sherpa-onnx has '" << it.expected
                     << "'. Rebuild it with third_party/sherpa-onnx-prebuilt/build_sherpa_onnx_host.sh "
                        "and point SHERPA_ONNX_HOST_LIBDIR at <out-dir>/lib.";
      }
    }
  }
};

[[maybe_unused]] ::testing::Environment* const kSherpaLibGuard =
    ::testing::AddGlobalTestEnvironment(new SherpaLibGuard);

}  // namespace
