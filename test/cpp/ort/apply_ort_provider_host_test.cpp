#include <gtest/gtest.h>

#include "ort/ApplyOrtProvider.h"

#include <onnxruntime/core/session/onnxruntime_c_api.h>

namespace {

const OrtApi* ResolveApi() {
  const OrtApiBase* base = OrtGetApiBase();
  if (base == nullptr || base->GetApi == nullptr) return nullptr;
  return base->GetApi(ORT_API_VERSION);
}

// Appending an execution provider logs through ORT's default logger, which
// only exists while an OrtEnv is alive. Every SDK caller creates its env before
// it builds session options (SharedOrtEnv() in the OCR backends, the cached env
// in the alignment code); the tests do the same so they also pass on their own
// and in any order, not only after another test left an env behind.
class ScopedOrtEnv {
 public:
  explicit ScopedOrtEnv(const OrtApi* api) : api_(api) {
    OrtStatus* st = api_->CreateEnv(ORT_LOGGING_LEVEL_WARNING,
                                    "apply-ort-provider-test", &env_);
    if (st != nullptr) {
      api_->ReleaseStatus(st);
      env_ = nullptr;
    }
  }
  ~ScopedOrtEnv() {
    if (env_ != nullptr) api_->ReleaseEnv(env_);
  }
  ScopedOrtEnv(const ScopedOrtEnv&) = delete;
  ScopedOrtEnv& operator=(const ScopedOrtEnv&) = delete;
  bool ok() const { return env_ != nullptr; }

 private:
  const OrtApi* api_;
  OrtEnv* env_ = nullptr;
};

}  // namespace

TEST(ApplyOrtProvider, CpuEmptyAndUnknownDoNotThrow) {
  const OrtApi* api = ResolveApi();
  ASSERT_NE(api, nullptr);
  ScopedOrtEnv env(api);
  ASSERT_TRUE(env.ok());
  ASSERT_NE(api->CreateSessionOptions, nullptr);
  ASSERT_NE(api->ReleaseSessionOptions, nullptr);

  OrtSessionOptions* opts = nullptr;
  ASSERT_EQ(api->CreateSessionOptions(&opts), nullptr);
  ASSERT_NE(opts, nullptr);

  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, ""));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "cpu"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "CPU"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "foo"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "qnn"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(nullptr, opts, "nnapi"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, nullptr, "nnapi"));

  api->ReleaseSessionOptions(opts);
}

TEST(ApplyOrtProvider, WrongPlatformDoesNotThrow) {
  const OrtApi* api = ResolveApi();
  ASSERT_NE(api, nullptr);
  ScopedOrtEnv env(api);
  ASSERT_TRUE(env.ok());
  OrtSessionOptions* opts = nullptr;
  ASSERT_EQ(api->CreateSessionOptions(&opts), nullptr);
  ASSERT_NE(opts, nullptr);

  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "nnapi"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "xnnpack"));
  EXPECT_NO_THROW(sherpa_onnx::ApplyOrtProvider(api, opts, "coreml"));

  api->ReleaseSessionOptions(opts);
}
