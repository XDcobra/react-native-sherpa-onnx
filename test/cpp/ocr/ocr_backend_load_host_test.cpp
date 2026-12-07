// The OCR engine's init attempt list (LoadOcrBackend): a backend whose load fails is released
// before the next attempt and before out of memory ends the list; the report names every attempt.

#include <gtest/gtest.h>

#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "OcrBackendLoad.h"

namespace sherpa_onnx {
namespace ocr {
namespace {

struct Counters {
  int created = 0;
  int released = 0;
  int destroyed = 0;
  std::vector<std::string> providers;
};

class FakeBackend : public OcrBackend {
 public:
  FakeBackend(Counters* c, std::string fail) : c_(c), fail_(std::move(fail)) { ++c_->created; }
  ~FakeBackend() override { ++c_->destroyed; }
  void Load(const std::string&, const OcrLoadOptions& options) override {
    c_->providers.push_back(options.provider);
    if (fail_ == "oom:" + options.provider) throw std::bad_alloc();
    if (fail_ == "throw:" + options.provider) throw std::runtime_error("load failed at " + options.provider);
    if (fail_ == "other:" + options.provider) throw 42;
  }
  OcrResult Recognize(const OcrFrameView&, const OcrRecognizeContext&) override { return {}; }
  void Release() override { ++c_->released; }
  const char* Family() const override { return "fake"; }

 private:
  Counters* c_;
  std::string fail_;
};

OcrBackendFactory Factory(Counters* c, const std::string& fail) {
  return [c, fail](const std::string&) { return std::make_unique<FakeBackend>(c, fail); };
}

OcrLoadOptions Options(const std::string& provider) {
  OcrLoadOptions o;
  o.provider = provider;
  return o;
}

TEST(OcrBackendLoad, OutOfMemoryReleasesTheHalfLoadedBackendAndEndsTheList) {
  Counters c;
  OcrBackendLoad r = LoadOcrBackend("fake", "/m", Options("cpu\ncpu"), Factory(&c, "oom:cpu"));
  EXPECT_FALSE(r.ladder.ok);
  EXPECT_TRUE(r.ladder.out_of_memory);
  EXPECT_EQ(r.backend, nullptr);
  EXPECT_EQ(c.created, 1);  // one attempt: out of memory ends the list
  EXPECT_EQ(c.released, 1);
  EXPECT_EQ(c.destroyed, 1);
  ASSERT_EQ(r.ladder.attempts.size(), 1u);
  EXPECT_EQ(r.ladder.attempts[0].reason, "out_of_memory");
  EXPECT_NE(r.ladder.ReportJson().find("\"kind\":\"out_of_memory\""), std::string::npos);
}

TEST(OcrBackendLoad, AFailedAttemptIsReleasedAndTheNextOneIsTried) {
  SetHostFactsForTesting([] {
    HostFacts f;
    f.platform = HostPlatform::kAndroid;
    f.android_api = 33;
    return f;
  }());
  SetOrtAvailableProvidersForTesting({"XnnpackExecutionProvider", "CPUExecutionProvider"});
  Counters c;
  OcrBackendLoad r =
      LoadOcrBackend("fake", "/m", Options("xnnpack\ncpu"), Factory(&c, "throw:xnnpack"));
  ClearHostFactsForTesting();
  ClearOrtAvailableProvidersForTesting();
  EXPECT_TRUE(r.ladder.ok);
  ASSERT_NE(r.backend, nullptr);
  EXPECT_EQ(r.ladder.execution_provider, "cpu");
  EXPECT_EQ(c.providers, (std::vector<std::string>{"xnnpack", "cpu"}));
  EXPECT_EQ(c.created, 2);
  EXPECT_EQ(c.released, 1);  // only the failed one
  EXPECT_EQ(c.destroyed, 1);
  ASSERT_EQ(r.ladder.attempts.size(), 2u);
  EXPECT_EQ(r.ladder.attempts[0].reason, "create_failed");
  EXPECT_EQ(r.ladder.attempts[0].message, "load failed at xnnpack");
  EXPECT_EQ(r.ladder.attempts[1].outcome, "created");
}

TEST(OcrBackendLoad, ANonStandardExceptionAlsoReleasesTheBackend) {
  Counters c;
  OcrBackendLoad r = LoadOcrBackend("fake", "/m", Options("cpu"), Factory(&c, "other:cpu"));
  EXPECT_FALSE(r.ladder.ok);
  EXPECT_FALSE(r.ladder.out_of_memory);
  EXPECT_EQ(r.backend, nullptr);
  EXPECT_EQ(c.released, 1);
  EXPECT_EQ(c.destroyed, 1);
  EXPECT_NE(r.ladder.ReportJson().find("\"kind\":\"init_failed\""), std::string::npos);
}

TEST(OcrBackendLoad, OwnSessionsTryNnapiWhateverTheSherpaBuild) {
  SetSherpaBuildFactsForTesting(SherpaBuildFacts{});
  SetHostFactsForTesting([] {
    HostFacts f;
    f.platform = HostPlatform::kAndroid;
    f.android_api = 33;
    return f;
  }());
  SetOrtAvailableProvidersForTesting({"NnapiExecutionProvider", "CPUExecutionProvider"});
  Counters c;
  OcrBackendLoad r = LoadOcrBackend("fake", "/m", Options("nnapi"), Factory(&c, ""));
  ClearSherpaBuildFactsForTesting();
  ClearHostFactsForTesting();
  ClearOrtAvailableProvidersForTesting();
  EXPECT_TRUE(r.ladder.ok);
  EXPECT_EQ(r.ladder.execution_provider, "nnapi");
  EXPECT_EQ(c.providers, (std::vector<std::string>{"nnapi"}));
}

}  // namespace
}  // namespace ocr
}  // namespace sherpa_onnx
