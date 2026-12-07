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

namespace {

bool Nnapi(const sherpa_onnx::OrtOptionMap& keys, uint32_t* flags, std::string* error) {
  return sherpa_onnx::ParseNnapiFlags(keys, flags, error);
}

}  // namespace

TEST(ParseNnapiFlags, AcceptsOnlyZeroOneTrueFalse) {
  uint32_t flags = 0xFFFF;
  std::string error;
  ASSERT_TRUE(Nnapi({{"NNAPI_FLAG_USE_FP16", "1"}, {"NNAPI_FLAG_USE_NCHW", "true"}}, &flags, &error));
  EXPECT_EQ(flags, 0x003u);
  ASSERT_TRUE(Nnapi({{"NNAPI_FLAG_USE_FP16", "0"}, {"NNAPI_FLAG_CPU_ONLY", "false"}}, &flags, &error));
  EXPECT_EQ(flags, 0u);
  ASSERT_TRUE(Nnapi({{"NNAPI_FLAG_CPU_DISABLED", "1"}}, &flags, &error));
  EXPECT_EQ(flags, 0x004u);
  ASSERT_TRUE(Nnapi({{"NNAPI_FLAG_CPU_ONLY", "true"}}, &flags, &error));
  EXPECT_EQ(flags, 0x008u);
  ASSERT_TRUE(Nnapi({}, &flags, &error));
  EXPECT_EQ(flags, 0u);
}

TEST(ParseNnapiFlags, RejectsOtherValues) {
  for (const char* v : {"", "2", "yes", "TRUE", "True", "on", " 1"}) {
    uint32_t flags = 0x1234;
    std::string error;
    EXPECT_FALSE(Nnapi({{"NNAPI_FLAG_USE_FP16", v}}, &flags, &error)) << "'" << v << "'";
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(flags, 0x1234u);
  }
}

TEST(ParseNnapiFlags, RejectsUnknownKey) {
  uint32_t flags = 0;
  std::string error;
  EXPECT_FALSE(Nnapi({{"NNAPI_FLAG_USE_NONE", "1"}}, &flags, &error));
  EXPECT_NE(error.find("NNAPI_FLAG_USE_NONE"), std::string::npos);
}

TEST(ParseNnapiFlags, RejectsCpuDisabledWithCpuOnly) {
  uint32_t flags = 0;
  std::string error;
  EXPECT_FALSE(Nnapi({{"NNAPI_FLAG_CPU_DISABLED", "1"}, {"NNAPI_FLAG_CPU_ONLY", "true"}}, &flags, &error));
  EXPECT_NE(error.find("cannot both be set"), std::string::npos);
  // a flag set to 0 does not count
  EXPECT_TRUE(Nnapi({{"NNAPI_FLAG_CPU_DISABLED", "1"}, {"NNAPI_FLAG_CPU_ONLY", "0"}}, &flags, &error));
  EXPECT_EQ(flags, 0x004u);
}
