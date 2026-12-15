#include "sherpa-onnx-punct-engine-wrapper.h"

#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

namespace {

bool FileExists(const std::string& path) {
  std::ifstream in(path);
  return in.good();
}

std::string EnvOrEmpty(const char* key) {
  const char* v = std::getenv(key);
  return v != nullptr ? std::string(v) : std::string();
}

bool HostInferenceEnabled() {
  const std::string v = EnvOrEmpty("SHERPA_HOST_INFERENCE");
  return v == "1" || v == "true" || v == "TRUE" || v == "yes" || v == "YES";
}

bool HaveOfflineFixture(std::string* model) {
  *model = EnvOrEmpty("SHERPA_PUNCT_OFFLINE_MODEL");
  return !model->empty() && FileExists(*model);
}

bool HaveOnlineFixture(std::string* model, std::string* bpe) {
  *model = EnvOrEmpty("SHERPA_PUNCT_ONLINE_MODEL");
  *bpe = EnvOrEmpty("SHERPA_PUNCT_ONLINE_BPE");
  if (model->empty() || bpe->empty()) return false;
  return FileExists(*model) && FileExists(*bpe);
}

}  // namespace

namespace {

sherpaonnx::PunctuationOfflineEngineConfig OfflineConfig(const std::string& path) {
  sherpaonnx::PunctuationOfflineEngineConfig c;
  c.ctTransformerPath = path;
  return c;
}

sherpaonnx::PunctuationOnlineEngineConfig OnlineConfig(const std::string& cnn, const std::string& bpe) {
  sherpaonnx::PunctuationOnlineEngineConfig c;
  c.cnnBilstmPath = cnn;
  c.bpeVocabPath = bpe;
  return c;
}

}  // namespace

TEST(PunctuationHost, OfflineInitRejectsEmptyPath) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  const auto r = punct.initialize(OfflineConfig(""));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, OfflineInitRejectsMissingFile) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  const auto r = punct.initialize(OfflineConfig("/no/such/ct_transformer.onnx"));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, OfflineAddBeforeInitFails) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  const auto r = punct.addPunctuation("hello world");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
}

TEST(PunctuationHost, OnlineInitRejectsEmptyPaths) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  const auto r = punct.initialize(OnlineConfig("", ""));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, OnlineInitRejectsMissingFiles) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  const auto r = punct.initialize(OnlineConfig("/no/such/cnn.onnx", "/no/such/bpe.vocab"));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, OnlineAddBeforeInitFails) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  const auto r = punct.addPunctuation("hello world");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
}

TEST(PunctuationHost, OfflineInitAddDestroyWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  std::string model;
  if (!HaveOfflineFixture(&model)) {
    GTEST_SKIP() << "Set SHERPA_PUNCT_OFFLINE_MODEL to a real ct_transformer "
                    ".onnx path";
  }

  sherpaonnx::OfflinePunctuationWrapper punct;
  const auto init = punct.initialize(OfflineConfig(model));
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(punct.isInitialized());

  const auto result = punct.addPunctuation("how are you");
  ASSERT_TRUE(result.success) << result.error;
  EXPECT_FALSE(result.text.empty());

  punct.release();
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, OnlineInitAddDestroyWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  std::string model;
  std::string bpe;
  if (!HaveOnlineFixture(&model, &bpe)) {
    GTEST_SKIP() << "Set SHERPA_PUNCT_ONLINE_MODEL and SHERPA_PUNCT_ONLINE_BPE";
  }

  sherpaonnx::OnlinePunctuationWrapper punct;
  const auto init = punct.initialize(OnlineConfig(model, bpe));
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(punct.isInitialized());

  const auto result = punct.addPunctuation("how are you");
  ASSERT_TRUE(result.success) << result.error;
  EXPECT_FALSE(result.text.empty());

  // The model leaves the last word open; the end of an input gets a full stop.
  const std::string input = "how are you doing today i want to go running";
  const auto open = punct.addPunctuation(input);
  ASSERT_TRUE(open.success) << open.error;
  ASSERT_FALSE(open.text.empty());
  EXPECT_NE(open.text.back(), '.') << open.text;
  const auto closed = punct.addPunctuation(input, true);
  ASSERT_TRUE(closed.success) << closed.error;
  EXPECT_EQ(closed.text, open.text + ".");

  punct.release();
  EXPECT_FALSE(punct.isInitialized());
}

TEST(PunctuationHost, EngineConfigInvariants) {
  std::string error;
  sherpaonnx::PunctuationOfflineEngineConfig off;
  EXPECT_FALSE(sherpaonnx::PunctuationOfflineEngineConfigInvariants(off, &error));
  EXPECT_NE(error.find("ct_transformer"), std::string::npos) << error;
  off.ctTransformerPath = "/m/ct.onnx";
  EXPECT_TRUE(sherpaonnx::PunctuationOfflineEngineConfigInvariants(off, &error));
  off.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::PunctuationOfflineEngineConfigInvariants(off, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  off.numThreads = 1;
  off.provider.clear();
  EXPECT_FALSE(sherpaonnx::PunctuationOfflineEngineConfigInvariants(off, &error));
  sherpaonnx::PunctuationOnlineEngineConfig on;
  on.cnnBilstmPath = "/m/c.onnx";
  EXPECT_FALSE(sherpaonnx::PunctuationOnlineEngineConfigInvariants(on, &error));
  EXPECT_NE(error.find("bpe_vocab"), std::string::npos) << error;
  on.bpeVocabPath = "/m/b.vocab";
  EXPECT_TRUE(sherpaonnx::PunctuationOnlineEngineConfigInvariants(on, &error));
}
