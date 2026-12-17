#include <gtest/gtest.h>

#include "common/SoNativeEnvLock.h"
#include "ort/ApplyOrtProvider.h"
#include "ort/QnnRuntime.h"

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

TEST(ApplyOrtProvider, QnnProbeUsesTheSelectedBackendAndRefusesConflictingKeys) {
  using namespace sherpa_onnx;
  OrtApi api{};
  OrtOptionMap received;
  // The fake API uses the opaque options pointer to capture exactly what ORT would receive.
  auto* options = reinterpret_cast<OrtSessionOptions*>(&received);
  api.SessionOptionsAppendExecutionProvider =
      [](OrtSessionOptions* options, const char* provider, const char* const* keys,
         const char* const* values, size_t count) noexcept -> OrtStatus* {
    EXPECT_STREQ(provider, "QNN");
    auto& out = *reinterpret_cast<OrtOptionMap*>(options);
    for (size_t i = 0; i < count; ++i) out[keys[i]] = values[i];
    return nullptr;
  };
  OrtProviderAttempt attempt;
  attempt.provider = "qnn";
  attempt.ep_options["htp_performance_mode"] = "balanced";
  std::string error;
  NativeEnvReadLock environment;
  EXPECT_TRUE(AppendQnnForProbe(&api, options, attempt, &error));
  EXPECT_EQ(received, attempt.ep_options);
  SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  EXPECT_TRUE(AppendQnnForProbe(&api, options, attempt, &error)) << error;
  EXPECT_EQ(received.at("backend_path"), QNN_STUB_LIB);
  EXPECT_EQ(received.at("htp_performance_mode"), "balanced");
  received.clear();
  attempt.ep_options["backend_path"] = kQnnBackendLibrary;
  EXPECT_FALSE(AppendQnnForProbe(&api, options, attempt, &error));
  attempt.ep_options = {{"backend_type", "htp"}};
  EXPECT_FALSE(AppendQnnForProbe(&api, options, attempt, &error));
  EXPECT_TRUE(received.empty());
  SetQnnLibrariesForTesting("", "");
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

namespace {

bool Xnnpack(const sherpa_onnx::OrtOptionMap& keys, sherpa_onnx::OrtOptionMap* out,
             std::string* error) {
  return sherpa_onnx::ParseXnnpackOptions(keys, out, error);
}

}  // namespace

TEST(ParseXnnpackOptions, AcceptsIntraOpNumThreadsDigits) {
  for (const char* v : {"2", "0", "123456789", "01"}) {
    sherpa_onnx::OrtOptionMap out;
    std::string error;
    ASSERT_TRUE(Xnnpack({{"intra_op_num_threads", v}}, &out, &error)) << v << ": " << error;
    EXPECT_EQ(out.size(), 1u);
    EXPECT_EQ(out["intra_op_num_threads"], v);
  }
  sherpa_onnx::OrtOptionMap out{{"stale", "1"}};
  std::string error;
  ASSERT_TRUE(Xnnpack({}, &out, &error));
  EXPECT_TRUE(out.empty());
}

TEST(ParseXnnpackOptions, RejectsUnknownKeysAndTypos) {
  for (const char* k : {"foo", "intra_op_threads", "Intra_op_num_threads", "inter_op_num_threads"}) {
    sherpa_onnx::OrtOptionMap out{{"keep", "me"}};
    std::string error;
    EXPECT_FALSE(Xnnpack({{k, "1"}}, &out, &error)) << k;
    EXPECT_NE(error.find(k), std::string::npos);
    EXPECT_EQ(out.count("keep"), 1u);
  }
  sherpa_onnx::OrtOptionMap out;
  std::string error;
  EXPECT_FALSE(Xnnpack({{"intra_op_num_threads", "2"}, {"foo", "1"}}, &out, &error));
}

TEST(ParseXnnpackOptions, RejectsOtherValues) {
  // "-1" and "+2" and "2abc" would be read by std::stoi; 10 digits do not fit in an int
  for (const char* v : {"", "-1", "+2", "2abc", " 2", "2 ", "1.5", "1234567890"}) {
    sherpa_onnx::OrtOptionMap out;
    std::string error;
    EXPECT_FALSE(Xnnpack({{"intra_op_num_threads", v}}, &out, &error)) << "'" << v << "'";
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(out.empty());
  }
}

TEST(ParseXnnpackOptions, SkipsSessionKeys) {
  sherpa_onnx::OrtOptionMap out;
  std::string error;
  ASSERT_TRUE(Xnnpack({{"intra_op_num_threads", "2"},
                       {"LogSeverityLevel", "3"},
                       {"EnableMemPattern", "0"},
                       {"DEBUG", "1"},
                       {"SessionConfig.session.intra_op.allow_spinning", "0"}},
                      &out, &error))
      << error;
  EXPECT_EQ(out.size(), 1u);
  EXPECT_EQ(out["intra_op_num_threads"], "2");
  ASSERT_TRUE(Xnnpack({{"LogSeverityLevel", "3"}}, &out, &error));
  EXPECT_TRUE(out.empty());
}
