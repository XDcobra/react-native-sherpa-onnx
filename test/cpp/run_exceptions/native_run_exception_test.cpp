// A C++ exception thrown by the engine (ONNX Runtime Run error, execution
// provider failure, out of memory) must come back from every wrapper as a
// failed result carrying the original text. It must never leave the wrapper:
// from a JNI frame or an Objective-C frame it ends in std::terminate and kills
// the app. The engine is replaced by fake_engine.cpp, which throws on demand.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"
#include "speaker-embedding-manager.h"
#include "speaker-embedding-runner.h"
#include "ort/CoreMlConfig.h"
#include "ort/NativeRunGuard.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "SherpaOnnx+StreamingPipeline.h"
#include "ort/OomInjection.h"
#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "fake_engine.h"

namespace {
sherpaonnx::AudioTaggingEngineConfig AtCfg(const std::string& provider) {
  sherpaonnx::AudioTaggingEngineConfig c;
  c.modelType = "ced";
  c.paths.model = "/m/ced.onnx";
  c.paths.labels = "/m/labels.csv";
  c.provider = provider;
  return c;
}
}  // namespace


// Test hook: while g_failNewAfterThrow is set, every allocation fails with
// std::bad_alloc, which is what a handler sees when memory is really exhausted.
namespace {
bool g_failNewAfterThrow = false;
}  // namespace

void* operator new(std::size_t size) {
  if (g_failNewAfterThrow) throw std::bad_alloc();
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using fake_engine::S;
using fake_engine::Throw;

namespace sherpaonnx::speaker_embedding {
thread_local std::promise<void>* waitingForExtractor = nullptr;
void OnPendingExtractorWait() {
  if (waitingForExtractor) waitingForExtractor->set_value();
}
}  // namespace sherpaonnx::speaker_embedding

namespace {

/** The resolved config these tests use: score 1, threshold 0.25, 1 trailing blank, 4 paths, 1 thread. */
sherpaonnx::KwsEngineConfig KwsCfg(const std::string& provider, bool withPaths = true) {
  sherpaonnx::KwsEngineConfig c;
  if (withPaths) {
    c.encoder = "/m/e";
    c.decoder = "/m/d";
    c.joiner = "/m/j";
    c.tokens = "/m/t";
    c.keywordsFile = "/m/k";
  }
  c.keywordsScore = 1.0f;
  c.keywordsThreshold = 0.25f;
  c.numTrailingBlanks = 1;
  c.maxActivePaths = 4;
  c.numThreads = 1;
  c.provider = provider;
  c.debug = false;
  return c;
}

class NativeRunExceptionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake_engine::Reset();
    // The pre-check reads the device facts and ONNX Runtime's list; the host build has no
    // XNNPACK / NNAPI, the fake engines take any. Android API 33; the Core ML tests say iOS.
    SetAndroid(33);
    sherpa_onnx::SetOrtAvailableProvidersForTesting(
        {"CoreMLExecutionProvider", "XnnpackExecutionProvider", "NnapiExecutionProvider",
         "CPUExecutionProvider"});
  }
  static void SetAndroid(int api) {
    sherpa_onnx::HostFacts f;
    f.platform = sherpa_onnx::HostPlatform::kAndroid;
    f.android_api = api;
    sherpa_onnx::SetHostFactsForTesting(f);
  }
  static void SetIos(int major, int minor = 0) {
    sherpa_onnx::HostFacts f;
    f.platform = sherpa_onnx::HostPlatform::kIos;
    f.os_major = major;
    f.os_minor = minor;
    sherpa_onnx::SetHostFactsForTesting(f);
  }
  void TearDown() override {
    sherpa_onnx::ClearOrtAvailableProvidersForTesting();
    sherpa_onnx::ClearHostFactsForTesting();
    // No handle, stream or result may leak, whatever path a call took.
    EXPECT_EQ(S().liveHandles, 0);
    EXPECT_EQ(S().liveStreams, 0);
    EXPECT_EQ(S().liveResults, 0);
  }
};

const std::vector<float> kPcm(1600, 0.1f);

bool Contains(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

}  // namespace

// ---- the guard itself -------------------------------------------------------

TEST_F(NativeRunExceptionTest, GuardKeepsStdExceptionText) {
  std::string error;
  EXPECT_FALSE(sherpaonnx::GuardNativeRun("Op", &error, [] {
    throw std::runtime_error("ORT said no");
  }));
  EXPECT_EQ(error, "Op failed: ORT said no");
}

TEST_F(NativeRunExceptionTest, GuardHandlesNonStdException) {
  std::string error;
  EXPECT_FALSE(sherpaonnx::GuardNativeRun("Op", &error, [] { throw 7; }));
  EXPECT_TRUE(Contains(error, "unknown C++ exception"));
}

// ---- out-of-memory report of the shared guard --------------------------------

TEST_F(NativeRunExceptionTest, GuardReportFlagsBadAllocAsOutOfMemory) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "OnlineRecognizer Decode", &failure,
      [] { fake_engine::ThrowNow(Throw::kBadAlloc); }));
  EXPECT_TRUE(failure.outOfMemory);
  EXPECT_TRUE(Contains(failure.message, "OnlineRecognizer Decode failed:"))
      << failure.message;
}

TEST_F(NativeRunExceptionTest, GuardReportDoesNotFlagOtherFailures) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "Op", &failure, [] { fake_engine::ThrowNow(Throw::kRuntimeError); }));
  EXPECT_FALSE(failure.outOfMemory);
  EXPECT_TRUE(Contains(failure.message, fake_engine::kRunMessage));

  sherpaonnx::NativeRunFailure unknown;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "Op", &unknown, [] { fake_engine::ThrowNow(Throw::kNonStd); }));
  EXPECT_FALSE(unknown.outOfMemory);
  EXPECT_TRUE(Contains(unknown.message, "unknown C++ exception"));
}

TEST_F(NativeRunExceptionTest, GuardReportStaysCleanOnSuccessAndNullFailure) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_TRUE(sherpaonnx::GuardNativeRunReport("Op", &failure, [] {}));
  EXPECT_FALSE(failure.outOfMemory);
  EXPECT_TRUE(failure.message.empty());
  // A caller that does not care passes nullptr; the exception is still caught.
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "Op", nullptr, [] { fake_engine::ThrowNow(Throw::kBadAlloc); }));
}

TEST_F(NativeRunExceptionTest, GuardKeepsBadAllocTextForStringCallers) {
  std::string error;
  EXPECT_FALSE(sherpaonnx::GuardNativeRun(
      "Op", &error, [] { fake_engine::ThrowNow(Throw::kBadAlloc); }));
  EXPECT_TRUE(Contains(error, "Op failed:")) << error;
}

TEST_F(NativeRunExceptionTest, SttRecognitionLabelsOrdinaryFailures) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport("STT recognition", &failure, [] {
    throw std::runtime_error("Decode failed");
  }));
  EXPECT_EQ(failure.message, "STT recognition failed: Decode failed");
  EXPECT_TRUE(sherpaonnx::ProviderFailureCode(failure.message).empty());
}

TEST_F(NativeRunExceptionTest, SttRecognitionPreservesRunCodeAndProvider) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport("STT recognition", &failure, [] {
    sherpa_onnx::RunEngine("STT", "nnapi", [] { throw std::runtime_error("Decode failed"); });
  }));
  EXPECT_FALSE(failure.outOfMemory);
  EXPECT_EQ(sherpaonnx::ProviderFailureCode(failure.message), "STT_PROVIDER_FAILED");
  EXPECT_EQ(sherpaonnx::ProviderFailureProvider(failure.message), "nnapi");
}

TEST_F(NativeRunExceptionTest, GuardReportsSuccess) {
  std::string error;
  int ran = 0;
  EXPECT_TRUE(sherpaonnx::GuardNativeRun("Op", &error, [&] { ++ran; }));
  EXPECT_EQ(ran, 1);
  EXPECT_TRUE(error.empty());
}

namespace {
sherpaonnx::PunctuationOfflineEngineConfig PunctOffline(const std::string& path, const std::string& provider) {
  sherpaonnx::PunctuationOfflineEngineConfig c;
  c.ctTransformerPath = path;
  c.provider = provider;
  return c;
}
sherpaonnx::PunctuationOnlineEngineConfig PunctOnline(const std::string& cnn, const std::string& bpe,
                                                      const std::string& provider) {
  sherpaonnx::PunctuationOnlineEngineConfig c;
  c.cnnBilstmPath = cnn;
  c.bpeVocabPath = bpe;
  c.provider = provider;
  return c;
}
}  // namespace

// ---- offline punctuation (the reported crash) --------------------------------

TEST_F(NativeRunExceptionTest, PunctuationPreservesNulAcrossCStringEngines) {
  sherpaonnx::OfflinePunctuationWrapper offline;
  sherpaonnx::OnlinePunctuationWrapper online;
  ASSERT_TRUE(offline.initialize(PunctOffline("/m/ct.onnx", "cpu")).success);
  ASSERT_TRUE(online.initialize(PunctOnline("/m/cnn.onnx", "/m/bpe.vocab", "cpu")).success);
  const std::string input("\0a\0\0b\0", 6);
  EXPECT_EQ(offline.addPunctuation(input).text, input);
  EXPECT_EQ(online.addPunctuation(input, false).text, input);
  EXPECT_EQ(online.addPunctuation(input, true).text, std::string("\0a\0\0b.\0", 7));
  EXPECT_EQ(online.addPunctuation(std::string("a\0\0", 3), true).text, std::string("a.\0\0", 4));
  EXPECT_EQ(S().liveResults, 0);
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationRunErrorRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize(PunctOffline("/m/ct.onnx", "xnnpack")).success);
  S().run = Throw::kRuntimeError;
  const auto r = punct.addPunctuation("hello world how are you");
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_TRUE(Contains(r.error, "SherpaOfflinePunctuationAddPunct")) << r.error;
  // The instance stays usable once the engine recovers.
  S().run = Throw::kNone;
  const auto again = punct.addPunctuation("hello world");
  EXPECT_TRUE(again.success) << again.error;
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationOutOfMemoryRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize(PunctOffline("/m/ct.onnx", "cpu")).success);
  S().run = Throw::kBadAlloc;
  const auto r = punct.addPunctuation("hello");
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, "bad_alloc")) << r.error;
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationNonStdExceptionRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize(PunctOffline("/m/ct.onnx", "cpu")).success);
  S().run = Throw::kNonStd;
  EXPECT_FALSE(punct.addPunctuation("hello").success);
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationCreateErrorRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  S().create = Throw::kRuntimeError;
  const auto r = punct.initialize(PunctOffline("/m/ct.onnx", "xnnpack"));
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_FALSE(punct.isInitialized());
}

// ---- online punctuation -----------------------------------------------------

TEST_F(NativeRunExceptionTest, OnlinePunctuationRunErrorRejects) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize(PunctOnline("/m/cnn.onnx", "/m/bpe.vocab", "cpu")).success);
  S().run = Throw::kRuntimeError;
  const auto r = punct.addPunctuation("hello world", false);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
}

TEST_F(NativeRunExceptionTest, OnlinePunctuationCreateErrorRejects) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(punct.initialize(PunctOnline("/m/cnn.onnx", "/m/bpe.vocab", "cpu")).success);
}

namespace {
sherpaonnx::EnhancementEngineConfig EnhCfg(const std::string& kind, const sherpaonnx::EnhancementModelPaths& paths,
                                           const std::string& provider) {
  sherpaonnx::EnhancementEngineConfig c;
  c.modelType = kind;
  c.paths = paths;
  c.provider = provider;
  return c;
}
}  // namespace

TEST_F(NativeRunExceptionTest, EnhancementEngineConfigInvariants) {
  std::string error;
  sherpaonnx::EnhancementEngineConfig c;
  EXPECT_FALSE(sherpaonnx::EnhancementEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "voxlock";
  c.paths.enrollModel = "/m/e.onnx";
  EXPECT_FALSE(sherpaonnx::EnhancementEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("chunkModel"), std::string::npos) << error;
  c.paths.chunkModel = "/m/c.onnx";
  EXPECT_TRUE(sherpaonnx::EnhancementEngineConfigInvariants(c, &error));
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::EnhancementEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::EnhancementEngineConfigInvariants(c, &error));
  // A wrapper rejects a config that breaks one (no clamping, no second detection).
  sherpaonnx::EnhancementWrapper enh;
  EXPECT_FALSE(enh.initialize(c).success);
  EXPECT_FALSE(enh.isInitialized());
}

namespace {
sherpaonnx::SeparationEngineConfig SepCfg(const std::string& kind, const sherpaonnx::SeparationModelPaths& paths,
                                          const std::string& provider) {
  sherpaonnx::SeparationEngineConfig c;
  c.modelType = kind;
  c.paths = paths;
  c.provider = provider;
  return c;
}
}  // namespace

TEST_F(NativeRunExceptionTest, SeparationEngineConfigInvariants) {
  std::string error;
  sherpaonnx::SeparationEngineConfig c;
  EXPECT_FALSE(sherpaonnx::SeparationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "spleeter";
  c.paths.vocals = "/m/v.onnx";
  EXPECT_FALSE(sherpaonnx::SeparationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("accompaniment"), std::string::npos) << error;
  c.paths.accompaniment = "/m/a.onnx";
  EXPECT_TRUE(sherpaonnx::SeparationEngineConfigInvariants(c, &error));
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::SeparationEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::SeparationEngineConfigInvariants(c, &error));
  // A wrapper rejects a config that breaks one (no clamping, no second detection).
  sherpaonnx::SeparationWrapper sep;
  EXPECT_FALSE(sep.initialize(c).success);
  EXPECT_FALSE(sep.isInitialized());
}

// ---- offline enhancement (the reported crash, dpdfnet8 + CoreML) ------------

TEST_F(NativeRunExceptionTest, OfflineEnhancementRunErrorRejects) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/dpdfnet8.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("dpdfnet", paths, "xnnpack")).success);
  S().run = Throw::kRuntimeError;
  const auto r = enh.runSamples(kPcm, 16000);
  EXPECT_FALSE(r.error.empty());
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_TRUE(r.samples.empty());
  // Recovers.
  S().run = Throw::kNone;
  const auto ok = enh.runSamples(kPcm, 16000);
  EXPECT_TRUE(ok.error.empty()) << ok.error;
  EXPECT_EQ(ok.samples.size(), kPcm.size());
}

TEST_F(NativeRunExceptionTest, OfflineEnhancementOutOfMemoryRejects) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("gtcrn", paths, "cpu")).success);
  S().run = Throw::kBadAlloc;
  EXPECT_FALSE(enh.runSamples(kPcm, 16000).error.empty());
}

// ---- VoxLock setVoiceSample: the C API returns -1 for a too short sample and after a caught exception

namespace {
std::vector<float> VoiceSample(size_t samples) { return std::vector<float>(samples, 0.1f); }
}  // namespace

// Writes the smallest .onnx file the metadata reader accepts: a ModelProto holding one
// metadata_props entry (field 14) voice_sample_seconds=<seconds>.
std::string WriteEnrollModelWithVoiceSampleSeconds(int seconds) {
  const std::string key = "voice_sample_seconds";
  const std::string value = std::to_string(seconds);
  std::string entry;
  entry += '\x0a';
  entry += static_cast<char>(key.size());
  entry += key;
  entry += '\x12';
  entry += static_cast<char>(value.size());
  entry += value;
  std::string proto;
  proto += '\x72';
  proto += static_cast<char>(entry.size());
  proto += entry;
  const std::string path = ::testing::TempDir() + "voxlock_enroll_meta_test.onnx";
  FILE* f = std::fopen(path.c_str(), "wb");
  EXPECT_NE(f, nullptr);
  if (f != nullptr) {
    std::fwrite(proto.data(), 1, proto.size(), f);
    std::fclose(f);
  }
  return path;
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleShorterThanTheModelsLengthIsReportedAsTooShort) {
  const std::string enrollPath = WriteEnrollModelWithVoiceSampleSeconds(3);
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = enrollPath;
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "cpu")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 2), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.engineFailed);
  EXPECT_TRUE(Contains(r.error, "too short")) << r.error;
  EXPECT_EQ(S().voiceSampleCalls, 1);
  std::remove(enrollPath.c_str());
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleLongEnoughForTheModelIsAnEngineFailure) {
  const std::string enrollPath = WriteEnrollModelWithVoiceSampleSeconds(3);
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = enrollPath;
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "cpu")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 5), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.engineFailed);
  EXPECT_FALSE(Contains(r.error, "too short")) << r.error;
  std::remove(enrollPath.c_str());
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleEngineFailureIsNotReportedAsTooShort) {
  // The offline engine stores the sample without running ORT: no provider code, whatever the provider.
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "xnnpack")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 5), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.outOfMemory);
  EXPECT_TRUE(r.engineFailed);
  EXPECT_FALSE(Contains(r.error, "too short")) << r.error;
  EXPECT_TRUE(r.errorCode.empty()) << r.errorCode;
}

TEST_F(NativeRunExceptionTest, OnlineVoxLockVoiceSampleEngineFailureUnderAProviderIsProviderFailed) {
  sherpaonnx::OnlineEnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "xnnpack")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 5), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.engineFailed);
  EXPECT_EQ(r.errorCode, "ENHANCEMENT_PROVIDER_FAILED");
  EXPECT_TRUE(Contains(r.error, "execution provider xnnpack")) << r.error;
}

TEST_F(NativeRunExceptionTest, OnlineVoxLockTooShortClipUnderAProviderIsNotProviderFailed) {
  // Readable metadata (3 s) and a 2 s clip: the model's length rejects it, not the provider.
  const std::string enrollPath = WriteEnrollModelWithVoiceSampleSeconds(3);
  sherpaonnx::OnlineEnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = enrollPath;
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "xnnpack")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 2), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.engineFailed);
  // No provider code: the bridges map a failure that is neither an engine failure nor out of
  // memory to ENHANCEMENT_INVALID_ARGUMENT.
  EXPECT_FALSE(r.outOfMemory);
  EXPECT_TRUE(r.errorCode.empty()) << r.errorCode;
  EXPECT_TRUE(Contains(r.error, "too short")) << r.error;
  std::remove(enrollPath.c_str());
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleEngineFailureOnCpuHasNoProviderCode) {
  sherpaonnx::OnlineEnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "cpu")).success);
  S().voiceSampleRc = -1;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 5), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.engineFailed);
  EXPECT_TRUE(r.errorCode.empty()) << r.errorCode;
  EXPECT_FALSE(Contains(r.error, "too short")) << r.error;
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleSwallowedAllocationFailureIsOutOfMemory) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "xnnpack")).success);
  S().voiceSampleRc = -1;
  S().voiceSampleAllocFailure = true;
  const auto r = enh.setVoiceSample(VoiceSample(16000 * 5), 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.outOfMemory);
  EXPECT_TRUE(r.errorCode.empty());
}

TEST_F(NativeRunExceptionTest, VoxLockVoiceSampleOfRequiredLengthIsStored) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("voxlock", paths, "cpu")).success);
  EXPECT_TRUE(enh.setVoiceSample(VoiceSample(16000 * 3), 16000).success);
}

TEST_F(NativeRunExceptionTest, OfflineEnhancementCreateErrorRejects) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  S().create = Throw::kRuntimeError;
  const auto r = enh.initialize(EnhCfg("gtcrn", paths, "xnnpack"));
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
}

TEST_F(NativeRunExceptionTest, OnlineEnhancementRunFlushResetReject) {
  sherpaonnx::OnlineEnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  ASSERT_TRUE(enh.initialize(EnhCfg("gtcrn", paths, "cpu")).success);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(enh.runSamples(kPcm, 16000).error.empty());
  EXPECT_FALSE(enh.flush().error.empty());
  enh.reset();  // void: must not throw out
  S().run = Throw::kNone;
  EXPECT_TRUE(enh.flush().error.empty());
}

// ---- audio tagging -----------------------------------------------------------

TEST_F(NativeRunExceptionTest, AudioTaggingRunErrorRejectsWithoutLeak) {
  sherpaonnx::AudioTaggingWrapper tagger;
  ASSERT_TRUE(tagger.initialize(AtCfg("cpu")).success);
  S().run = Throw::kRuntimeError;
  const auto r = tagger.compute(kPcm, 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_TRUE(r.events.empty());
  S().run = Throw::kNone;
  const auto ok = tagger.compute(kPcm, 16000);
  EXPECT_TRUE(ok.success) << ok.error;
  EXPECT_EQ(ok.events.size(), 1u);
}

TEST_F(NativeRunExceptionTest, AudioTaggingCreateErrorRejects) {
  sherpaonnx::AudioTaggingWrapper tagger;
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(tagger.initialize(AtCfg("cpu")).success);
}

TEST_F(NativeRunExceptionTest, AudioTaggingEngineConfigInvariants) {
  std::string error;
  sherpaonnx::AudioTaggingEngineConfig c;
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "ced";
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("model path"), std::string::npos) << error;
  c.paths.model = "/m/ced.onnx";
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("labels"), std::string::npos) << error;
  c.paths.labels = "/m/labels.csv";
  EXPECT_TRUE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  c.topK = 0;
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("topK >= 1"), std::string::npos) << error;
  c.topK = 5;
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::AudioTaggingEngineConfigInvariants(c, &error));
  // A wrapper rejects a config that breaks one (no clamping, no second detection).
  sherpaonnx::AudioTaggingWrapper tagger;
  EXPECT_FALSE(tagger.initialize(c).success);
  EXPECT_FALSE(tagger.isInitialized());
}

namespace {
sherpaonnx::LanguageIdEngineConfig SlidCfg(const std::string& encoder, const std::string& decoder,
                                           const std::string& provider) {
  sherpaonnx::LanguageIdEngineConfig c;
  c.modelType = "whisper";
  c.paths.encoder = encoder;
  c.paths.decoder = decoder;
  c.provider = provider;
  return c;
}
}  // namespace

TEST_F(NativeRunExceptionTest, LanguageIdEngineConfigInvariants) {
  std::string error;
  sherpaonnx::LanguageIdEngineConfig c;
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "whisper";
  c.tailPaddings = -2;
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("tailPaddings >= -1"), std::string::npos) << error;
  c.tailPaddings = -1;  // the model's own
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("encoder"), std::string::npos) << error;
  c.paths.encoder = "/m/enc.onnx";
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("decoder"), std::string::npos) << error;
  c.paths.decoder = "/m/dec.onnx";
  EXPECT_TRUE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::LanguageIdEngineConfigInvariants(c, &error));
  // A wrapper rejects a config that breaks one (no clamping, no second detection).
  sherpaonnx::SpokenLanguageIdWrapper slid;
  EXPECT_FALSE(slid.initialize(c).success);
  EXPECT_FALSE(slid.isInitialized());
}

// ---- spoken language identification ----------------------------------------

TEST_F(NativeRunExceptionTest, SlidRunErrorRejectsWithoutLeak) {
  sherpaonnx::SpokenLanguageIdWrapper slid;
  ASSERT_TRUE(slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", "cpu")).success);
  S().run = Throw::kRuntimeError;
  const auto r = slid.compute(kPcm, 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  S().run = Throw::kNone;
  const auto ok = slid.compute(kPcm, 16000);
  EXPECT_TRUE(ok.success) << ok.error;
  EXPECT_EQ(ok.lang, "en");
}

TEST_F(NativeRunExceptionTest, SlidCreateErrorRejects) {
  sherpaonnx::SpokenLanguageIdWrapper slid;
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", "cpu")).success);
}

// ---- keyword spotting and VAD (create) ---------------------------------------

TEST_F(NativeRunExceptionTest, KeywordSpotterCreateErrorRejects) {
  sherpaonnx::KwsEngineWrapper kws;
  S().create = Throw::kRuntimeError;
  const auto r = kws.initialize(KwsCfg("cpu"));
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_FALSE(kws.isInitialized());
}

TEST_F(NativeRunExceptionTest, KeywordStreamCreateErrorReturnsFalse) {
  sherpaonnx::KwsEngineWrapper kws;
  ASSERT_TRUE(kws.initialize(KwsCfg("cpu"))
                  .success);
  S().run = Throw::kRuntimeError;  // keywords that cannot be encoded throw
  EXPECT_FALSE(kws.createStream("s1", "bad keywords"));
  S().run = Throw::kNone;
  EXPECT_TRUE(kws.createStream("s1", ""));
  kws.release();
}

TEST_F(NativeRunExceptionTest, VadCreateErrorRejects) {
  sherpaonnx::VadEngineWrapper vad;
  sherpaonnx::VadEngineConfig cfg;
  cfg.modelType = "silero_vad";
  cfg.modelPath = "/m/silero.onnx";
  S().create = Throw::kRuntimeError;
  const auto r = vad.initialize(cfg);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
}

// ---- speaker embedding runner and manager -------------------------------------

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingComputeErrorFailsWithoutLeak) {
  using namespace sherpaonnx::speaker_embedding;
  SpeakerEmbeddingRunner runner;
  EmbeddingRunnerOptions opts;
  opts.model_path = "/m/titanet.onnx";
  ASSERT_TRUE(runner.Acquire(opts).ok);
  std::vector<float> embedding;
  S().run = Throw::kRuntimeError;
  const Status st = runner.ComputeFull(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000,
                                       &embedding);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrCompute);
  EXPECT_TRUE(Contains(st.message, fake_engine::kRunMessage)) << st.message;
  EXPECT_TRUE(embedding.empty());
  S().run = Throw::kNone;
  EXPECT_TRUE(runner.ComputeFull(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000,
                                 &embedding)
                  .ok);
  EXPECT_EQ(embedding.size(), 4u);
  runner.Release();
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingCreateErrorFails) {
  using namespace sherpaonnx::speaker_embedding;
  SpeakerEmbeddingRunner runner;
  EmbeddingRunnerOptions opts;
  opts.model_path = "/m/titanet-create-error.onnx";
  S().create = Throw::kRuntimeError;
  const Status st = runner.Acquire(opts);
  EXPECT_FALSE(st.ok);
  EXPECT_TRUE(Contains(st.message, fake_engine::kRunMessage)) << st.message;
}

TEST_F(NativeRunExceptionTest, SpeakerManagerAddErrorFails) {
  using namespace sherpaonnx::speaker_embedding;
  SpeakerEmbeddingManagerCore manager;
  ASSERT_TRUE(manager.Create(4).ok);
  S().run = Throw::kRuntimeError;
  const Status st = manager.Add("alice", std::vector<float>(4, 0.5f), 1);
  EXPECT_FALSE(st.ok);
  EXPECT_TRUE(Contains(st.message, fake_engine::kRunMessage)) << st.message;
  manager.Release();
}

TEST_F(NativeRunExceptionTest, SpeakerManagerCreateErrorFails) {
  using namespace sherpaonnx::speaker_embedding;
  SpeakerEmbeddingManagerCore manager;
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(manager.Create(4).ok);
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingEngineConfigInvariants) {
  std::string error;
  sherpaonnx::SpeakerEmbeddingEngineConfig c;
  EXPECT_FALSE(sherpaonnx::SpeakerEmbeddingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("modelType"), std::string::npos) << error;
  c.modelType = "nemo";
  EXPECT_FALSE(sherpaonnx::SpeakerEmbeddingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("model"), std::string::npos) << error;
  c.paths.model = "/m/spk.onnx";
  EXPECT_TRUE(sherpaonnx::SpeakerEmbeddingEngineConfigInvariants(c, &error));
  c.numThreads = 0;
  EXPECT_FALSE(sherpaonnx::SpeakerEmbeddingEngineConfigInvariants(c, &error));
  EXPECT_NE(error.find("numThreads >= 1"), std::string::npos) << error;
  c.numThreads = 1;
  c.provider.clear();
  EXPECT_FALSE(sherpaonnx::SpeakerEmbeddingEngineConfigInvariants(c, &error));
  // A wrapper rejects a config that breaks one (no clamping, no second detection).
  sherpaonnx::SpeakerEmbeddingExtractorWrapper extractor;
  const auto rejected = extractor.initialize(c);
  EXPECT_FALSE(rejected.success);
  EXPECT_FALSE(extractor.isInitialized());
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingExtractorInitFlagsOutOfMemory) {
  sherpaonnx::SpeakerEmbeddingEngineConfig c;
  c.modelType = "nemo";
  c.paths.model = "/m/titanet-oom.onnx";
  sherpaonnx::SpeakerEmbeddingExtractorWrapper extractor;
  S().create = Throw::kBadAlloc;
  const auto oom = extractor.initialize(c);
  EXPECT_FALSE(oom.success);
  EXPECT_TRUE(oom.outOfMemory);
  S().create = Throw::kRuntimeError;
  const auto failed = extractor.initialize(c);
  EXPECT_FALSE(failed.success);
  EXPECT_FALSE(failed.outOfMemory);
  S().create = Throw::kNone;
  const auto ok = extractor.initialize(c);
  EXPECT_TRUE(ok.success) << ok.error;
  EXPECT_EQ(ok.modelType, "nemo");
  EXPECT_TRUE(extractor.isInitialized());
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingManagerCreateFlagsOutOfMemory) {
  sherpaonnx::SpeakerEmbeddingManagerWrapper manager;
  bool oom = false;
  S().create = Throw::kBadAlloc;
  EXPECT_FALSE(manager.create(4, &oom));
  EXPECT_TRUE(oom);
  S().create = Throw::kNone;
  EXPECT_TRUE(manager.create(4, &oom));
  EXPECT_FALSE(oom);
  EXPECT_TRUE(manager.isInitialized());
  EXPECT_FALSE(manager.create(0, &oom));
}

// ---- source separation ----------------------------------------------------------

TEST_F(NativeRunExceptionTest, SeparationRunErrorRejects) {
  sherpaonnx::SeparationWrapper sep;
  sherpaonnx::SeparationModelPaths paths;
  paths.vocals = "/m/vocals.onnx";
  paths.accompaniment = "/m/accompaniment.onnx";
  ASSERT_TRUE(sep.initialize(SepCfg("spleeter", paths, "cpu")).success);
  S().run = Throw::kRuntimeError;
  const auto r = sep.processMonoSamples(kPcm, 44100);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_TRUE(r.stems.empty());
  S().run = Throw::kBadAlloc;
  const auto oom = sep.processMonoSamples(kPcm, 44100);
  EXPECT_FALSE(oom.success);
  EXPECT_TRUE(oom.outOfMemory) << oom.error;
  EXPECT_TRUE(Contains(oom.error, "bad_alloc")) << oom.error;
  EXPECT_FALSE(r.outOfMemory);
  S().run = Throw::kNone;
  const auto ok = sep.processMonoSamples(kPcm, 44100);
  EXPECT_TRUE(ok.success) << ok.error;
}

TEST_F(NativeRunExceptionTest, SeparationProgressSinkThrowDoesNotFailTheRun) {
  sherpaonnx::SeparationWrapper sep;
  sherpaonnx::SeparationModelPaths paths;
  paths.vocals = "/m/vocals.onnx";
  paths.accompaniment = "/m/accompaniment.onnx";
  ASSERT_TRUE(sep.initialize(SepCfg("spleeter", paths, "cpu")).success);
  std::vector<std::pair<int32_t, int32_t>> steps;
  const auto r = sep.processMonoSamples(kPcm, 44100, [&](int32_t done, int32_t total) {
    steps.emplace_back(done, total);
    throw std::runtime_error("sink failed");
  });
  EXPECT_TRUE(r.success) << r.error;
  EXPECT_EQ(r.stems.size(), 2u);
  EXPECT_EQ(steps.size(), 2u);
}

// ---- init attempts: a failure forced at each provider ------------------------
// The fake engine reads the step from the provider string the ladder hands
// over (`coreml` -> `coreml/NeuralNetwork`, `coreml:<config file>` ->
// `coreml/<ModelFormat>`), fails Create or a Run there, and records every Create.
// A string is one attempt, a list ('\n') is tried in order; nothing is added.
// Init creates the engine and runs nothing.

namespace {

// What an init gave back: success, the provider that runs, the module's out-of-memory
// flag/code, and the attempt report (ProviderLadderResult::ReportJson) of the init.
struct InitOut {
  bool ok = false;
  std::string provider;
  bool oom = false;
  std::string report;
};

InitOut MakeInit(bool ok, const std::string& provider, bool oom, const std::string& report) {
  InitOut o;
  o.ok = ok;
  o.provider = provider;
  o.oom = oom;
  o.report = report;
  return o;
}

struct Engine {
  const char* name;
  // Initializes with `provider` (a request: entries joined by '\n').
  std::function<InitOut(const std::string&)> init;
  // One run after init; returns the error code the wrapper gives ("" = none).
  std::function<std::string()> runErrorCode;
  std::function<void()> release;
};

std::vector<Engine> AllEngines() {
  static sherpaonnx::OfflinePunctuationWrapper punct;
  static sherpaonnx::OnlinePunctuationWrapper onlinePunct;
  static sherpaonnx::EnhancementWrapper enh;
  static sherpaonnx::OnlineEnhancementWrapper onlineEnh;
  static sherpaonnx::AudioTaggingWrapper tagger;
  static sherpaonnx::SpokenLanguageIdWrapper slid;
  static sherpaonnx::KwsEngineWrapper kws;
  static sherpaonnx::VadEngineWrapper vad;
  static sherpaonnx::SeparationWrapper sep;
  static sherpaonnx::speaker_embedding::SpeakerEmbeddingRunner runner;
  static int runnerModel = 0;
  return {
      {"offline punctuation",
       [](const std::string& p) {
         auto r = punct.initialize(PunctOffline("/m/ct.onnx", p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] { return punct.addPunctuation("hello").errorCode; }, [] { punct.release(); }},
      {"online punctuation",
       [](const std::string& p) {
         auto r = onlinePunct.initialize(PunctOnline("/m/cnn.onnx", "/m/bpe.vocab", p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] { return onlinePunct.addPunctuation("hello", false).errorCode; },
       [] { onlinePunct.release(); }},
      {"offline enhancement",
       [](const std::string& p) {
         sherpaonnx::EnhancementModelPaths paths;
         paths.model = "/m/gtcrn.onnx";
         auto r = enh.initialize(EnhCfg("gtcrn", paths, p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] { return enh.runSamples(kPcm, 16000).errorCode; }, [] { enh.release(); }},
      {"online enhancement",
       [](const std::string& p) {
         sherpaonnx::EnhancementModelPaths paths;
         paths.model = "/m/gtcrn.onnx";
         auto r = onlineEnh.initialize(EnhCfg("gtcrn", paths, p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] { return onlineEnh.runSamples(kPcm, 16000).errorCode; },
       [] { onlineEnh.release(); }},
      {"audio tagging",
       [](const std::string& p) {
         auto r = tagger.initialize(AtCfg(p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] {
         return tagger.compute(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000).errorCode;
       },
       [] { tagger.release(); }},
      {"language id",
       [](const std::string& p) {
         auto r = slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] {
         return slid.compute(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000).errorCode;
       },
       [] { slid.release(); }},
      {"keyword spotting",
       [](const std::string& p) {
         auto r = kws.initialize(KwsCfg(p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       nullptr, [] { kws.release(); }},
      {"vad",
       [](const std::string& p) {
         sherpaonnx::VadEngineConfig cfg;
         cfg.modelType = "silero_vad";
         cfg.modelPath = "/m/silero.onnx";
         cfg.provider = p;
         auto r = vad.initialize(cfg);
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       nullptr, [] { vad.release(); }},
      {"separation",
       [](const std::string& p) {
         sherpaonnx::SeparationModelPaths paths;
         paths.vocals = "/m/vocals.onnx";
         paths.accompaniment = "/m/acc.onnx";
         auto r = sep.initialize(SepCfg("spleeter", paths, p));
         return MakeInit(r.success, r.executionProvider, r.outOfMemory, r.providerReport);
       },
       [] {
         return sep.processMonoSamples(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000)
             .errorCode;
       },
       [] { sep.release(); }},
      {"speaker embedding",
       [](const std::string& p) {
         sherpaonnx::speaker_embedding::EmbeddingRunnerOptions opts;
         // A new model path per init: the runner shares extractors per key.
         opts.model_path = "/m/titanet-" + std::to_string(++runnerModel) + ".onnx";
         opts.provider = p;
         const auto st = runner.Acquire(opts);
         return MakeInit(st.ok, runner.executionProvider(),
                         st.code == sherpaonnx::speaker_embedding::kErrOutOfMemory,
                         runner.providerReport());
       },
       [] {
         std::vector<float> e;
         return runner.ComputeFull(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000, &e)
             .code;
       },
       [] { runner.Release(); }},
  };
}

const std::string kMlp = "coreml/MLProgram";
const std::string kNn = "coreml/NeuralNetwork";

}  // namespace

TEST_F(NativeRunExceptionTest, EveryEngineCpuInitHasOneCreateAndNoRun) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {"cpu"};  // a run during init would fail it
    const auto r = e.init("cpu");
    EXPECT_TRUE(r.ok) << e.name;
    EXPECT_EQ(r.provider, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"cpu"})) << e.name;
    EXPECT_NE(r.report.find("\"kind\":\"ok\""), std::string::npos) << e.name << r.report;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineRunFailureIsNoInitFallback) {
  // A provider that creates the engine but fails its runs: init keeps it, the
  // run reports the failure.
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {"xnnpack"};
    const auto r = e.init("xnnpack");
    EXPECT_TRUE(r.ok) << e.name;
    EXPECT_EQ(r.provider, "xnnpack") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"xnnpack"})) << e.name;
    if (e.runErrorCode) {
      const std::string code = e.runErrorCode();
      EXPECT_NE(code.find("_PROVIDER_FAILED"), std::string::npos) << e.name << ": " << code;
    }
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineAStringIsOneAttemptWithNoImplicitCpu) {
  // xnnpack / nnapi / coreml as a string: a create failure fails the init as a
  // provider failure, and no cpu is tried behind it.
  for (const Engine& e : AllEngines()) {
    for (const std::string provider : {"xnnpack", "nnapi", "coreml"}) {
      fake_engine::Reset();
      if (provider == "coreml") SetIos(17);
      S().createFailSteps = {provider == "coreml" ? kNn : provider};
      const auto r = e.init(provider);
      EXPECT_FALSE(r.ok) << e.name << " " << provider;
      EXPECT_FALSE(r.oom) << e.name << " " << provider;
      EXPECT_EQ(S().createdSteps,
                (std::vector<std::string>{provider == "coreml" ? kNn : provider}))
          << e.name;
      EXPECT_NE(r.report.find("\"kind\":\"provider_failed\",\"provider\":\"" + provider + "\""),
                std::string::npos)
          << e.name << " " << r.report;
      SetAndroid(33);
      e.release();
    }
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineAListFallsToTheNextEntry) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    SetIos(17);
    S().createFailSteps = {kNn};
    const auto r = e.init("coreml\ncpu");
    EXPECT_TRUE(r.ok) << e.name;
    EXPECT_EQ(r.provider, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn, "cpu"})) << e.name;
    EXPECT_NE(r.report.find("\"provider\":\"coreml\",\"outcome\":\"failed\",\"reason\":\"create_failed\""),
              std::string::npos)
        << e.name << " " << r.report;
    SetAndroid(33);
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineEveryAttemptFailingWithCpuLastIsAnInitFailure) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    SetIos(17);
    S().createFailSteps = {kNn, "cpu"};
    const auto r = e.init("coreml\ncpu");
    EXPECT_FALSE(r.ok) << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn, "cpu"})) << e.name;
    EXPECT_NE(r.report.find("\"kind\":\"init_failed\""), std::string::npos) << e.name << r.report;
    SetAndroid(33);
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineCoreMlFileIsOneAttemptAsItIs) {
  // `coreml:<file>`: the file's ModelFormat decides; nothing is added behind it.
  const std::string file = ::testing::TempDir() + "/sdk2-coreml-mlprogram.cfg";
  {
    FILE* f = std::fopen(file.c_str(), "w");
    ASSERT_NE(f, nullptr);
    std::fputs("ModelFormat=MLProgram\n", f);
    std::fclose(f);
  }
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    SetIos(17);
    S().createFailSteps = {kMlp};
    const auto r = e.init("coreml:" + file);
    EXPECT_FALSE(r.ok) << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp})) << e.name;
    S().createFailSteps.clear();
    S().createdSteps.clear();
    const auto ok = e.init("coreml:" + file);
    EXPECT_TRUE(ok.ok) << e.name;
    EXPECT_EQ(ok.provider, "coreml") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp})) << e.name;
    SetAndroid(33);
    e.release();
  }
  std::remove(file.c_str());
}

TEST_F(NativeRunExceptionTest, EveryEnginePlainCoreMlIsOnnxRuntimesDefaultOnEveryIosVersion) {
  for (const auto version : {std::make_pair(15, 1), std::make_pair(16, 0), std::make_pair(17, 0),
                             std::make_pair(26, 0)}) {
    for (const Engine& e : AllEngines()) {
      fake_engine::Reset();
      SetIos(version.first, version.second);
      const auto r = e.init("coreml");
      EXPECT_TRUE(r.ok) << e.name << " iOS " << version.first;
      EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn})) << e.name << version.first;
      e.release();
    }
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineNnapiBelowApi27IsUnavailableWithoutACreate) {
  for (const int api : {24, 26}) {
    for (const Engine& e : AllEngines()) {
      fake_engine::Reset();
      SetAndroid(api);
      const auto r = e.init("nnapi");
      EXPECT_FALSE(r.ok) << e.name << api;
      EXPECT_FALSE(r.oom) << e.name;
      EXPECT_TRUE(S().createdSteps.empty()) << e.name << api;
      EXPECT_NE(r.report.find("\"outcome\":\"unavailable\",\"reason\":\"os_version\""),
                std::string::npos)
          << e.name << r.report;
      const auto list = e.init("nnapi\ncpu");
      EXPECT_TRUE(list.ok) << e.name;
      EXPECT_EQ(list.provider, "cpu") << e.name;
      e.release();
    }
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineRunFailureUnderCoreMlIsProviderFailed) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    SetIos(17);
    ASSERT_TRUE(e.init("coreml").ok) << e.name;
    S().run = Throw::kRuntimeError;
    const std::string code = e.runErrorCode();
    EXPECT_NE(code.find("_PROVIDER_FAILED"), std::string::npos) << e.name << ": " << code;
    S().run = Throw::kNone;
    SetAndroid(33);
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineRunFailureOnCpuKeepsItsCode) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("cpu").ok) << e.name;
    S().run = Throw::kRuntimeError;
    EXPECT_EQ(e.runErrorCode().find("_PROVIDER_FAILED"), std::string::npos) << e.name;
    S().run = Throw::kNone;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineOutOfMemoryOffCpuIsNoProviderFailure) {
  // Out of memory keeps the module's own code on every provider.
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("xnnpack").ok) << e.name;
    S().run = Throw::kBadAlloc;
    const std::string code = e.runErrorCode();
    EXPECT_EQ(code.find("_PROVIDER_FAILED"), std::string::npos) << e.name << ": " << code;
    S().run = Throw::kNone;
    e.release();
  }
}

// ---- PROVIDER_FAILED is for engine runs only ---------------------------------
// Under a provider other than cpu, a call after release, invalid input or a
// missing stream keeps its own code; only a failure of the engine call itself
// becomes <MODULE>_PROVIDER_FAILED.

TEST_F(NativeRunExceptionTest, EveryEngineCallAfterReleaseOffCpuIsNoProviderFailure) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("xnnpack").ok) << e.name;
    e.release();
    S().run = Throw::kRuntimeError;  // an engine call would throw now
    EXPECT_EQ(e.runErrorCode().find("_PROVIDER_FAILED"), std::string::npos) << e.name;
    S().run = Throw::kNone;
  }
}

TEST_F(NativeRunExceptionTest, InvalidInputOffCpuIsNoProviderFailure) {
  // No samples: the wrappers answer without an engine call (one would throw here).
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  S().run = Throw::kNone;
  ASSERT_TRUE(enh.initialize(EnhCfg("gtcrn", paths, "xnnpack")).success);
  S().run = Throw::kRuntimeError;
  const auto enhOut = enh.runSamples(std::vector<float>{}, 16000);
  EXPECT_EQ(enhOut.errorCode.find("_PROVIDER_FAILED"), std::string::npos) << enhOut.errorCode;
  enh.release();

  sherpaonnx::AudioTaggingWrapper tagger;
  S().run = Throw::kNone;
  ASSERT_TRUE(tagger.initialize(AtCfg("xnnpack")).success);
  S().run = Throw::kRuntimeError;
  const auto tagOut = tagger.compute(nullptr, 0, 16000);
  EXPECT_EQ(tagOut.errorCode.find("_PROVIDER_FAILED"), std::string::npos) << tagOut.errorCode;
  tagger.release();

  sherpaonnx::SpokenLanguageIdWrapper slid;
  S().run = Throw::kNone;
  ASSERT_TRUE(slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", "xnnpack")).success);
  S().run = Throw::kRuntimeError;
  const auto slidOut = slid.compute(nullptr, 0, 16000);
  EXPECT_EQ(slidOut.errorCode.find("_PROVIDER_FAILED"), std::string::npos) << slidOut.errorCode;
  slid.release();

  sherpaonnx::speaker_embedding::SpeakerEmbeddingRunner runner;
  sherpaonnx::speaker_embedding::EmbeddingRunnerOptions opts;
  opts.model_path = "/m/titanet-invalid-input.onnx";
  opts.provider = "xnnpack";
  S().run = Throw::kNone;
  ASSERT_TRUE(runner.Acquire(opts).ok);
  S().run = Throw::kRuntimeError;
  std::vector<float> embedding;
  const auto st = runner.ComputeFull(nullptr, 0, 16000, &embedding);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code.find("_PROVIDER_FAILED"), std::string::npos) << st.code;
  runner.Release();
  S().run = Throw::kNone;
}

TEST_F(NativeRunExceptionTest, StreamingEngineRunsOffCpuNameTheirCode) {
  // KWS decode and VAD accept go through RunEngine: off cpu the error names
  // KWS_PROVIDER_FAILED / VAD_PROVIDER_FAILED and keeps that code through the
  // JNI guard; on cpu, or for a missing stream, nothing changes.
  for (const std::string provider : {"xnnpack", "cpu"}) {
    fake_engine::Reset();
    sherpaonnx::KwsEngineWrapper kws;
    ASSERT_TRUE(kws.initialize(KwsCfg(provider))
                    .success);
    ASSERT_TRUE(kws.createStream("s1", ""));
    S().run = Throw::kRuntimeError;
    EXPECT_NO_THROW(kws.decode("no-such-stream"));
    std::string guarded;
    EXPECT_FALSE(sherpaonnx::GuardNativeRun("SherpaOnnxDecodeKeywordStream", &guarded,
                                            [&] { kws.decode("s1"); }));
    if (provider == "cpu") {
      EXPECT_EQ(guarded.find("_PROVIDER_FAILED"), std::string::npos) << guarded;
    } else {
      EXPECT_EQ(guarded.rfind("KWS_PROVIDER_FAILED: ", 0), 0u) << guarded;
      EXPECT_NE(guarded.find("(execution provider xnnpack)"), std::string::npos) << guarded;
    }
    S().run = Throw::kNone;
    kws.releaseStream("s1");
    kws.release();

    sherpaonnx::VadEngineWrapper vad;
    sherpaonnx::VadEngineConfig cfg;
    cfg.modelType = "silero_vad";
    cfg.modelPath = "/m/silero.onnx";
    cfg.provider = provider;
    ASSERT_TRUE(vad.initialize(cfg).success);
    S().run = Throw::kRuntimeError;
    EXPECT_NO_THROW(vad.acceptWaveform(nullptr, 0));  // invalid input: no engine call
    guarded.clear();
    EXPECT_FALSE(sherpaonnx::GuardNativeRun("SherpaOnnxVoiceActivityDetectorAcceptWaveform",
                                            &guarded, [&] {
                                              vad.acceptWaveform(kPcm.data(),
                                                                 static_cast<int32_t>(kPcm.size()));
                                            }));
    if (provider == "cpu") {
      EXPECT_EQ(guarded.find("_PROVIDER_FAILED"), std::string::npos) << guarded;
    } else {
      EXPECT_EQ(guarded.rfind("VAD_PROVIDER_FAILED: ", 0), 0u) << guarded;
    }
    S().run = Throw::kNone;
    vad.release();
  }
}

TEST_F(NativeRunExceptionTest, RunEngineMapsOnlyEngineFailuresOffCpu) {
  using sherpa_onnx::RunEngine;
  // Off cpu: the code at the start, the provider at the end.
  try {
    RunEngine("STT", "coreml", [] { throw std::runtime_error("Decode failed"); });
    ADD_FAILURE() << "no throw";
  } catch (const std::exception& e) {
    EXPECT_STREQ(e.what(), "STT_PROVIDER_FAILED: Decode failed (execution provider coreml)");
  }
  // cpu: unchanged.
  try {
    RunEngine("STT", "cpu", [] { throw std::runtime_error("Decode failed"); });
    ADD_FAILURE() << "no throw";
  } catch (const std::exception& e) {
    EXPECT_STREQ(e.what(), "Decode failed");
  }
  // Out of memory keeps its type (and so its OUT_OF_MEMORY code) on every provider.
  EXPECT_THROW(RunEngine("STT", "coreml", [] { throw std::bad_alloc(); }), std::bad_alloc);
  // Already tagged: not tagged twice.
  try {
    RunEngine("STT", "coreml", [] {
      throw std::runtime_error("STT_PROVIDER_FAILED: x (execution provider coreml)");
    });
  } catch (const std::exception& e) {
    EXPECT_STREQ(e.what(), "STT_PROVIDER_FAILED: x (execution provider coreml)");
  }
  EXPECT_EQ(RunEngine("STT", "coreml", [] { return 7; }), 7);
  // The guards keep the code at the start; other messages get the operation.
  std::string error;
  EXPECT_FALSE(sherpaonnx::GuardNativeRun("Decode", &error, [] {
    throw std::runtime_error("KWS_PROVIDER_FAILED: x (execution provider nnapi)");
  }));
  EXPECT_EQ(error, "KWS_PROVIDER_FAILED: x (execution provider nnapi)");
  EXPECT_FALSE(sherpaonnx::GuardNativeRun("Decode", &error,
                                          [] { throw std::runtime_error("stt_provider_failed: x"); }));
  EXPECT_EQ(error, "Decode failed: stt_provider_failed: x");
  EXPECT_EQ(sherpa_onnx::RunErrorText("PUNCTUATION_PROVIDER_FAILED", "boom (execution provider coreml)"),
            "PUNCTUATION_PROVIDER_FAILED: boom (execution provider coreml)");
  EXPECT_EQ(sherpa_onnx::RunErrorText("", "boom"), "boom");
  EXPECT_EQ(sherpa_onnx::RunErrorText("DIARIZATION_INFERENCE_FAILED", "boom"), "boom");
}

TEST_F(NativeRunExceptionTest, ProviderOrtDoesNotListIsUnavailableNeverCpu) {
  // An accelerated provider this ONNX Runtime lacks is an unavailable attempt: no engine
  // is created on cpu behind it; a list moves on.
  sherpa_onnx::SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    const auto r = e.init("xnnpack");
    EXPECT_FALSE(r.ok) << e.name;
    EXPECT_TRUE(S().createdSteps.empty()) << e.name;
    EXPECT_NE(r.report.find("\"reason\":\"not_compiled\""), std::string::npos) << e.name << r.report;
    const auto list = e.init("xnnpack\ncpu");
    EXPECT_TRUE(list.ok) << e.name;
    EXPECT_EQ(list.provider, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"cpu"})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineUnknownProviderIsAnUnavailableAttempt) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    const auto r = e.init("no-such-provider");
    EXPECT_FALSE(r.ok) << e.name;
    EXPECT_TRUE(S().createdSteps.empty()) << e.name;
    EXPECT_NE(r.report.find("\"reason\":\"unknown_provider\""), std::string::npos) << e.name << r.report;
  }
}

// ---- out of memory and provider failures together -------------------------
// Out of memory keeps the module's own code on every provider: at init it ends
// the ladder (no later step is tried), at run it is never PROVIDER_FAILED, also
// when ONNX Runtime caught the allocation failure and rethrew it as text. A
// provider failure keeps its `<MODULE>_PROVIDER_FAILED: ...` text through the guards.

TEST_F(NativeRunExceptionTest, EveryEngineOutOfMemoryAtInitEndsTheListAndSetsTheFlag) {
  // Typed std::bad_alloc, or an ONNX Runtime allocation failure that reached the guard as
  // text: the module's out-of-memory flag/code is set, the next entry is never tried, and the
  // report says `out_of_memory` (a wrapper that returned false would show here as a retry).
  for (const Throw kind : {Throw::kBadAlloc, Throw::kOrtBadAllocText}) {
    for (const Engine& e : AllEngines()) {
      fake_engine::Reset();
      SetIos(17);
      S().create = kind;
      const auto r = e.init("coreml\ncpu");
      EXPECT_FALSE(r.ok) << e.name;
      EXPECT_TRUE(r.oom) << e.name << ": the out-of-memory flag is not set";
      EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn})) << e.name;
      EXPECT_NE(r.report.find("\"kind\":\"out_of_memory\""), std::string::npos) << e.name << r.report;
      EXPECT_NE(r.report.find("\"reason\":\"out_of_memory\""), std::string::npos) << e.name;
      S().create = Throw::kNone;
      SetAndroid(33);
      e.release();
    }
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineAnAcceleratorsDeviceMemoryErrorGoesToTheNextAttempt) {
  // "out of memory" in an accelerator's own words is a provider failure, not process memory.
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    SetIos(17);
    S().createFailSteps = {kNn};
    S().createFailText = "Neural Engine: out of memory";
    const auto r = e.init("coreml\ncpu");
    EXPECT_TRUE(r.ok) << e.name;
    EXPECT_FALSE(r.oom) << e.name;
    EXPECT_EQ(r.provider, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn, "cpu"})) << e.name;
    // As the only entry it is a provider failure (not <MODULE>_OUT_OF_MEMORY).
    e.release();
    fake_engine::Reset();
    SetIos(17);
    S().createFailSteps = {kNn};
    S().createFailText = "Neural Engine: out of memory";
    const auto only = e.init("coreml");
    EXPECT_FALSE(only.ok) << e.name;
    EXPECT_FALSE(only.oom) << e.name;
    EXPECT_NE(only.report.find("\"kind\":\"provider_failed\""), std::string::npos) << e.name << only.report;
    SetAndroid(33);
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, InitOutOfMemoryOnAProviderStepKeepsTheFlag) {
  fake_engine::Reset();
  SetIos(17);
  S().create = Throw::kBadAlloc;
  sherpaonnx::OfflinePunctuationWrapper punct;
  const auto p = punct.initialize(PunctOffline("/m/ct.onnx", "coreml"));
  EXPECT_FALSE(p.success);
  EXPECT_TRUE(p.outOfMemory) << p.error;
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  const auto en = enh.initialize(EnhCfg("gtcrn", paths, "coreml"));
  EXPECT_FALSE(en.success);
  EXPECT_TRUE(en.outOfMemory) << en.error;
  sherpaonnx::speaker_embedding::SpeakerEmbeddingRunner runner;
  sherpaonnx::speaker_embedding::EmbeddingRunnerOptions opts;
  opts.model_path = "/m/titanet-oom-init.onnx";
  opts.provider = "coreml";
  const auto st = runner.Acquire(opts);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, sherpaonnx::speaker_embedding::kErrOutOfMemory) << st.message;
  EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kNn, kNn, kNn}));
  S().create = Throw::kNone;
}

TEST_F(NativeRunExceptionTest, EveryEngineOutOfMemoryTextOffCpuIsNoProviderFailure) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("xnnpack").ok) << e.name;
    S().run = Throw::kOrtBadAllocText;
    const std::string code = e.runErrorCode();
    EXPECT_EQ(code.find("_PROVIDER_FAILED"), std::string::npos) << e.name << ": " << code;
    S().run = Throw::kNone;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, GuardsKeepAProviderFailureText) {
  const std::string text = "STT_PROVIDER_FAILED: boom (execution provider coreml)";
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport("Decode", &failure,
                                                [&] { throw std::runtime_error(text); }));
  EXPECT_EQ(failure.message, text);
  EXPECT_FALSE(failure.outOfMemory);
  std::string error;
  bool outOfMemory = true;
  EXPECT_FALSE(sherpaonnx::GuardNativeRun("Decode", &error, &outOfMemory,
                                          [&] { throw std::runtime_error(text); }));
  EXPECT_EQ(error, text);
  EXPECT_FALSE(outOfMemory);
  // The text detector is the one the guards use while handling a bad_alloc.
  EXPECT_TRUE(sherpaonnx::IsProviderFailureMessage(text.c_str()));
  EXPECT_FALSE(sherpaonnx::IsProviderFailureMessage(static_cast<const char*>(nullptr)));
  EXPECT_FALSE(sherpaonnx::IsProviderFailureMessage("_PROVIDER_FAILED: x"));
  EXPECT_FALSE(sherpaonnx::IsProviderFailureMessage("STT_PROVIDER_FAILED:x"));
  EXPECT_FALSE(sherpaonnx::IsProviderFailureMessage("Decode failed: STT_PROVIDER_FAILED: x"));
  // The provider the pipeline completion sends as `errorProvider`.
  EXPECT_EQ(sherpaonnx::ProviderFailureProvider(
                "STT_PROVIDER_FAILED: boom (execution provider coreml)"),
            "coreml");
  EXPECT_EQ(sherpaonnx::ProviderFailureProvider("STT_PROVIDER_FAILED: boom"), "unknown");
  EXPECT_EQ(sherpaonnx::ProviderFailureProvider("boom (execution provider )"), "unknown");
  // The last match wins, and the code check needs a module prefix.
  EXPECT_EQ(sherpaonnx::ProviderFailureProvider(
                "X_PROVIDER_FAILED: a (execution provider nnapi) b (execution provider cpu)"),
            "cpu");
  EXPECT_TRUE(sherpaonnx::IsProviderFailedCode("STT_PROVIDER_FAILED"));
  EXPECT_FALSE(sherpaonnx::IsProviderFailedCode("_PROVIDER_FAILED"));
  EXPECT_FALSE(sherpaonnx::IsProviderFailedCode("STT_FAILED"));
  // An out-of-memory init failure inside the ladder's build is rethrown, not reported.
  EXPECT_THROW(sherpaonnx::GuardNativeRunRethrowOom("Create", &error,
                                                    [] { throw std::bad_alloc(); }),
               std::bad_alloc);
  EXPECT_FALSE(sherpaonnx::GuardNativeRunRethrowOom(
      "Create", &error, [] { throw std::runtime_error("boom"); }));
  EXPECT_EQ(error, "Create failed: boom");
}

// ---- out-of-memory flag of every module's offline run and init -----------------
// A std::bad_alloc (or an ONNX Runtime allocation failure that reached the guard
// as text) comes back as `outOfMemory` next to the original text; every other
// failure keeps outOfMemory false.

TEST_F(NativeRunExceptionTest, GuardResultFlagsOutOfMemory) {
  struct R {
    std::string error;
    bool outOfMemory = false;
  };
  R oom;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunResult(
      "Op", &oom, [] { fake_engine::ThrowNow(Throw::kBadAlloc); }));
  EXPECT_TRUE(oom.outOfMemory);
  EXPECT_TRUE(Contains(oom.error, "Op failed:")) << oom.error;
  R text;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunResult(
      "Op", &text, [] { fake_engine::ThrowNow(Throw::kOrtBadAllocText); }));
  EXPECT_TRUE(text.outOfMemory) << text.error;
  EXPECT_TRUE(Contains(text.error, "std::bad_alloc")) << text.error;
  R other;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunResult(
      "Op", &other, [] { fake_engine::ThrowNow(Throw::kRuntimeError); }));
  EXPECT_FALSE(other.outOfMemory);
}

TEST_F(NativeRunExceptionTest, AllocationFailureTextIsRecognized) {
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("std::bad_alloc"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("bad_alloc"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("bad allocation"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText(
      "Failed to allocate memory for requested buffer of size 123"));
  // Case-insensitive.
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("STD::BAD_ALLOC"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("FAILED TO ALLOCATE MEMORY"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText(std::string("x: std::bad_alloc")));
}

TEST_F(NativeRunExceptionTest, AllocationFailureTextIgnoresAnAcceleratorsDeviceMemory) {
  // Process memory only: an accelerator says "out of memory" in its own words, and that is
  // a provider failure (the next attempt may work), never <MODULE>_OUT_OF_MEMORY.
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("CUDA out of memory"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("Out Of Memory"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("Neural Engine: out of memory"));
  EXPECT_FALSE(sherpaonnx::IsOutOfMemory(std::runtime_error("NNAPI driver: out of memory")));
}

TEST_F(NativeRunExceptionTest, AllocationFailureTextIgnoresOtherOrtMessages) {
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("different ranks"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(nullptr));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(""));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(fake_engine::kRunMessage));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(
      "Non-zero status code returned while running Conv node. Name:'/conv1'"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(
      "Got invalid dimensions for input: input for the following indices"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(
      "Load model from /m/model.onnx failed:Protobuf parsing failed."));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText(
      "Type Error: Tensor element type mismatch (allocator not found)"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("Failed to load the model"));
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("memory mapped file is empty"));
}

TEST_F(NativeRunExceptionTest, IsOutOfMemoryMatchesTypeOrText) {
  EXPECT_TRUE(sherpaonnx::IsOutOfMemory(std::bad_alloc()));
  EXPECT_TRUE(sherpaonnx::IsOutOfMemory(std::runtime_error("std::bad_alloc")));
  EXPECT_FALSE(sherpaonnx::IsOutOfMemory(std::runtime_error("different ranks")));
}

TEST_F(NativeRunExceptionTest, SttGuardMapsAllocationFailureTextToOutOfMemory) {
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "STT recognition", &failure, [] { fake_engine::ThrowNow(Throw::kOrtBadAllocText); }));
  EXPECT_TRUE(failure.outOfMemory);
}

TEST_F(NativeRunExceptionTest, PunctuationOutOfMemoryFlag) {
  sherpaonnx::OfflinePunctuationWrapper off;
  S().create = Throw::kBadAlloc;
  const auto init = off.initialize(PunctOffline("/m/ct.onnx", "cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(off.initialize(PunctOffline("/m/ct.onnx", "cpu")).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(off.addPunctuation("hello").outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(off.addPunctuation("hello").outOfMemory);
  sherpaonnx::OnlinePunctuationWrapper on;
  S().run = Throw::kNone;
  ASSERT_TRUE(on.initialize(PunctOnline("/m/cnn.onnx", "/m/bpe.vocab", "cpu")).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(on.addPunctuation("hello world", false).outOfMemory);
}

TEST_F(NativeRunExceptionTest, EnhancementOutOfMemoryFlag) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  S().create = Throw::kBadAlloc;
  const auto init = enh.initialize(EnhCfg("gtcrn", paths, "cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(enh.initialize(EnhCfg("gtcrn", paths, "cpu")).success);
  S().run = Throw::kBadAlloc;
  const auto oom = enh.runSamples(kPcm, 16000);
  EXPECT_TRUE(oom.outOfMemory);
  EXPECT_FALSE(oom.error.empty());
  S().run = Throw::kOrtBadAllocText;
  EXPECT_TRUE(enh.runSamples(kPcm, 16000).outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(enh.runSamples(kPcm, 16000).outOfMemory);
}

TEST_F(NativeRunExceptionTest, AudioTaggingOutOfMemoryFlag) {
  sherpaonnx::AudioTaggingWrapper tagger;
  S().create = Throw::kBadAlloc;
  const auto init = tagger.initialize(AtCfg("cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(tagger.initialize(AtCfg("cpu")).success);
  S().run = Throw::kBadAlloc;
  const auto r = tagger.compute(kPcm, 16000);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(tagger.compute(kPcm, 16000).outOfMemory);
}

TEST_F(NativeRunExceptionTest, SlidOutOfMemoryFlag) {
  sherpaonnx::SpokenLanguageIdWrapper slid;
  S().create = Throw::kBadAlloc;
  const auto init = slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", "cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(slid.initialize(SlidCfg("/m/enc.onnx", "/m/dec.onnx", "cpu")).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(slid.compute(kPcm, 16000).outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(slid.compute(kPcm, 16000).outOfMemory);
}

TEST_F(NativeRunExceptionTest, KwsAndVadInitOutOfMemoryFlag) {
  sherpaonnx::KwsEngineWrapper kws;
  S().create = Throw::kBadAlloc;
  const auto k = kws.initialize(KwsCfg("cpu"));
  EXPECT_FALSE(k.success);
  EXPECT_TRUE(k.outOfMemory);
  sherpaonnx::VadEngineWrapper vad;
  sherpaonnx::VadEngineConfig cfg;
  cfg.modelType = "silero_vad";
  cfg.modelPath = "/m/silero.onnx";
  const auto v = vad.initialize(cfg);
  EXPECT_FALSE(v.success);
  EXPECT_TRUE(v.outOfMemory);
}

TEST_F(NativeRunExceptionTest, KeywordStreamOutOfMemoryIsRethrown) {
  sherpaonnx::KwsEngineWrapper kws;
  ASSERT_TRUE(kws.initialize(KwsCfg("cpu"))
                  .success);
  S().run = Throw::kBadAlloc;
  // Not "keywords cannot be encoded" (false): the caller's guard must see it.
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "KWS createStream", &failure, [&] { kws.createStream("s1", "bad keywords"); }));
  EXPECT_TRUE(failure.outOfMemory);
  S().run = Throw::kNone;
  kws.release();
}

TEST_F(NativeRunExceptionTest, SeparationInitOutOfMemoryFlag) {
  sherpaonnx::SeparationWrapper sep;
  sherpaonnx::SeparationModelPaths paths;
  paths.vocals = "/m/vocals.onnx";
  paths.accompaniment = "/m/accompaniment.onnx";
  S().create = Throw::kBadAlloc;
  const auto init = sep.initialize(SepCfg("spleeter", paths, "cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(sep.initialize(SepCfg("spleeter", paths, "cpu")).outOfMemory);
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingOutOfMemoryCode) {
  using namespace sherpaonnx::speaker_embedding;
  SpeakerEmbeddingRunner runner;
  EmbeddingRunnerOptions opts;
  opts.model_path = "/m/titanet-oom.onnx";
  S().create = Throw::kBadAlloc;
  const Status init = runner.Acquire(opts);
  EXPECT_FALSE(init.ok);
  EXPECT_EQ(init.code, kErrOutOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(runner.Acquire(opts).ok);
  std::vector<float> embedding;
  S().run = Throw::kBadAlloc;
  const Status st = runner.ComputeFull(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000,
                                       &embedding);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, kErrOutOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_EQ(runner.ComputeFull(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000,
                               &embedding)
                .code,
            kErrCompute);
  S().run = Throw::kNone;
  runner.Release();
}

// ---- debug-only fault injection: spec parser and matcher -------------------------

TEST(OomInjectionTest, MatchesModulePhaseAndAll) {
  using sherpaonnx::OomInjectionMatches;
  using sherpaonnx::OomPhase;
  EXPECT_TRUE(OomInjectionMatches("enhancement", "enhancement", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("enhancement", "enhancement", OomPhase::kInit));
  EXPECT_TRUE(OomInjectionMatches("enhancement:run", "enhancement", OomPhase::kRun));
  EXPECT_TRUE(OomInjectionMatches("enhancement:init", "enhancement", OomPhase::kInit));
  EXPECT_FALSE(OomInjectionMatches("enhancement:init", "enhancement", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("enhancement", "separation", OomPhase::kRun));
  EXPECT_TRUE(OomInjectionMatches("all", "language_id", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("all", "language_id", OomPhase::kInit));
  EXPECT_TRUE(OomInjectionMatches("all:init", "kws", OomPhase::kInit));
}

TEST(OomInjectionTest, ParsesListsWithSpacesAndRejectsGarbage) {
  using sherpaonnx::OomInjectionMatches;
  using sherpaonnx::OomPhase;
  EXPECT_TRUE(OomInjectionMatches("stt:init, vad ,kws:run", "vad", OomPhase::kRun));
  EXPECT_TRUE(OomInjectionMatches("stt:init, vad ,kws:run", "stt", OomPhase::kInit));
  EXPECT_TRUE(OomInjectionMatches("stt:init, vad ,kws:run", "kws", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("stt:init, vad ,kws:run", "stt", OomPhase::kRun));
  // A prefix is not a match; an unknown phase matches nothing; empty and null are off.
  EXPECT_FALSE(OomInjectionMatches("audio", "audio_tagging", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("audio_tagging", "audio", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("kws:later", "kws", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches("", "kws", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches(",,", "kws", OomPhase::kRun));
  EXPECT_FALSE(OomInjectionMatches(nullptr, "kws", OomPhase::kRun));
}

TEST(OomInjectionTest, ThrowsBadAllocOnlyWhenTheEnvironmentSwitchMatches) {
  using sherpaonnx::MaybeInjectOom;
  using sherpaonnx::OomPhase;
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  EXPECT_NO_THROW(MaybeInjectOom("vad", OomPhase::kRun));  // unset: cheap no-op
  setenv("SHERPA_ONNX_INJECT_OOM", "vad:init", 1);
  EXPECT_NO_THROW(MaybeInjectOom("vad", OomPhase::kRun));
  EXPECT_THROW(MaybeInjectOom("vad", OomPhase::kInit), std::bad_alloc);
  EXPECT_NO_THROW(MaybeInjectOom("kws", OomPhase::kInit));
  setenv("SHERPA_ONNX_INJECT_OOM", "all", 1);
  EXPECT_THROW(MaybeInjectOom("kws", OomPhase::kRun), std::bad_alloc);
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  EXPECT_NO_THROW(MaybeInjectOom("kws", OomPhase::kRun));
}

TEST(OomInjectionTest, RuntimeOverrideTakesPrecedenceOverTheEnvironment) {
  using sherpaonnx::MaybeInjectOom;
  using sherpaonnx::OomPhase;
  EXPECT_TRUE(sherpaonnx::IsOomInjectionAvailable());
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  sherpaonnx::SetOomInjectionOverride(nullptr);

  // Override alone switches the injection on, and CurrentOomInjectionSpec shows it.
  EXPECT_TRUE(sherpaonnx::SetOomInjectionOverride("vad:init"));
  EXPECT_EQ(sherpaonnx::CurrentOomInjectionSpec(), "vad:init");
  EXPECT_THROW(MaybeInjectOom("vad", OomPhase::kInit), std::bad_alloc);
  EXPECT_NO_THROW(MaybeInjectOom("vad", OomPhase::kRun));

  // The override wins over a different environment value ...
  setenv("SHERPA_ONNX_INJECT_OOM", "kws", 1);
  EXPECT_NO_THROW(MaybeInjectOom("kws", OomPhase::kRun));
  EXPECT_THROW(MaybeInjectOom("vad", OomPhase::kInit), std::bad_alloc);

  // ... an empty override switches the injection off although the variable is set ...
  sherpaonnx::SetOomInjectionOverride("");
  EXPECT_EQ(sherpaonnx::CurrentOomInjectionSpec(), "");
  EXPECT_NO_THROW(MaybeInjectOom("kws", OomPhase::kRun));

  // ... and clearing it falls back to the environment.
  sherpaonnx::SetOomInjectionOverride(nullptr);
  EXPECT_EQ(sherpaonnx::CurrentOomInjectionSpec(), "kws");
  EXPECT_THROW(MaybeInjectOom("kws", OomPhase::kRun), std::bad_alloc);
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  EXPECT_EQ(sherpaonnx::CurrentOomInjectionSpec(), "");
}

TEST(OomInjectionTest, OverrideHoldsAllModulesBothPhasesBeyondOneHundredTwentyEightBytes) {
  using sherpaonnx::MaybeInjectOom;
  using sherpaonnx::OomPhase;
  std::string spec;
  for (const char* m : {"stt", "tts", "enhancement", "separation", "audio_tagging",
                        "language_id", "punctuation", "speaker_embedding", "alignment",
                        "diarization", "vad"}) {
    spec += std::string(m) + ":run," + m + ":init,";
  }
  spec += "kws:init";
  ASSERT_GT(spec.size(), 128u);
  sherpaonnx::SetOomInjectionOverride(spec.c_str());
  EXPECT_THROW(MaybeInjectOom("vad", OomPhase::kRun), std::bad_alloc);
  EXPECT_THROW(MaybeInjectOom("kws", OomPhase::kInit), std::bad_alloc);
  EXPECT_NO_THROW(MaybeInjectOom("kws", OomPhase::kRun));
  sherpaonnx::SetOomInjectionOverride(nullptr);
}

TEST_F(NativeRunExceptionTest, InjectedOutOfMemoryIsHandledLikeARealOne) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  setenv("SHERPA_ONNX_INJECT_OOM", "enhancement:init", 1);
  const auto init = enh.initialize(EnhCfg("gtcrn", paths, "cpu"));
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory) << init.error;
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  ASSERT_TRUE(enh.initialize(EnhCfg("gtcrn", paths, "cpu")).success);
  setenv("SHERPA_ONNX_INJECT_OOM", "enhancement", 1);
  const auto run = enh.runSamples(kPcm, 16000);
  EXPECT_TRUE(run.outOfMemory) << run.error;
  EXPECT_TRUE(run.samples.empty());
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  EXPECT_TRUE(enh.runSamples(kPcm, 16000).error.empty());
}

// ---- the handlers must not allocate their way out of a bad_alloc -------------
// When memory is really gone, building the failure text can throw bad_alloc again.
// The guard must still return false with the out-of-memory flag set and must not
// let an exception escape to JNI / Objective-C.

TEST_F(NativeRunExceptionTest, GuardSurvivesAllocationFailureWhileReporting) {
  sherpaonnx::NativeRunFailure failure;
  const std::string longOperation(200, 'x');  // does not fit the inline buffer
  g_failNewAfterThrow = true;
  bool ok = true;
  EXPECT_NO_THROW(ok = sherpaonnx::GuardNativeRunReport(
                      longOperation.c_str(), &failure, [] { throw std::bad_alloc(); }));
  g_failNewAfterThrow = false;
  EXPECT_FALSE(ok);
  EXPECT_TRUE(failure.outOfMemory);
  EXPECT_FALSE(failure.message.empty());
}

TEST_F(NativeRunExceptionTest, NativeBadAllocCopiesWithoutAllocating) {
  const sherpaonnx::NativeBadAlloc original(std::string(200, 'y'));
  g_failNewAfterThrow = true;
  const sherpaonnx::NativeBadAlloc copy(original);  // shares the text
  const size_t length = std::strlen(copy.what());
  g_failNewAfterThrow = false;
  EXPECT_EQ(length, 200u);
}

TEST_F(NativeRunExceptionTest, NativeBadAllocFallsBackToStdText) {
  const std::string text(200, 'z');
  g_failNewAfterThrow = true;
  const sherpaonnx::NativeBadAlloc fallback(text);
  g_failNewAfterThrow = false;
  EXPECT_STREQ(fallback.what(), "std::bad_alloc");
}

// ---- segment-based live pipelines stop on a provider failure -------------------------
// Out of memory and a run that failed off cpu are fatal for the pipeline (it stops at once and
// completes with the code); any other failure is recorded and the next segment still runs.
// The iOS worker (OfflineLivePipelineWorker::recordFailure) and the Kotlin
// PipelineFailures.classify (PipelineFailuresTest) apply the same rule.

TEST(PipelineFailureKindTest, ProviderFailureIsFatal) {
  const std::runtime_error e("STT_PROVIDER_FAILED: boom (execution provider coreml)");
  const auto kind = sherpa_onnx::ClassifyPipelineFailure(&e, "STT_OUT_OF_MEMORY");
  EXPECT_TRUE(kind.provider_failed);
  EXPECT_FALSE(kind.out_of_memory);
  EXPECT_TRUE(kind.fatal());
}

TEST(PipelineFailureKindTest, OutOfMemoryIsFatalByTypeTextOrModuleCode) {
  const std::bad_alloc typed;
  EXPECT_TRUE(sherpa_onnx::ClassifyPipelineFailure(&typed, "STT_OUT_OF_MEMORY").out_of_memory);
  const std::runtime_error text("Failed to allocate memory for requested buffer of size 1");
  EXPECT_TRUE(sherpa_onnx::ClassifyPipelineFailure(&text, "STT_OUT_OF_MEMORY").fatal());
  const SoCodedError code("STT_OUT_OF_MEMORY", "no memory");
  const auto kind = sherpa_onnx::ClassifyPipelineFailure(&code, "STT_OUT_OF_MEMORY");
  EXPECT_TRUE(kind.out_of_memory);
  EXPECT_FALSE(kind.provider_failed);
}

TEST(PipelineFailureKindTest, OutOfMemoryWinsOverAProviderFailureText) {
  const std::bad_alloc typed;
  const auto kind = sherpa_onnx::ClassifyPipelineFailure(&typed, "STT_OUT_OF_MEMORY");
  EXPECT_FALSE(kind.provider_failed);
}

TEST(PipelineFailureKindTest, AnAcceleratorsDeviceMemoryErrorIsAProviderFailureNotOutOfMemory) {
  const std::runtime_error e("TTS_PROVIDER_FAILED: Neural Engine: out of memory (execution provider coreml)");
  const auto kind = sherpa_onnx::ClassifyPipelineFailure(&e, "TTS_OUT_OF_MEMORY");
  EXPECT_FALSE(kind.out_of_memory);
  EXPECT_TRUE(kind.provider_failed);
  EXPECT_TRUE(kind.fatal());
  // The pipeline's error code is the provider code, never the out-of-memory one.
  EXPECT_EQ(so_streaming_pipeline_error_code(e, "TTS_OUT_OF_MEMORY", "TTS_FAILED"),
            "TTS_PROVIDER_FAILED");
}

TEST(PipelineFailureKindTest, OtherFailuresStayNonFatal) {
  const std::runtime_error e("Decode failed: bad input");
  const auto kind = sherpa_onnx::ClassifyPipelineFailure(&e, "STT_OUT_OF_MEMORY");
  EXPECT_FALSE(kind.fatal());
  EXPECT_FALSE(sherpa_onnx::ClassifyPipelineFailure(nullptr, "STT_OUT_OF_MEMORY").fatal());
  EXPECT_EQ(so_streaming_pipeline_error_code(e, "STT_OUT_OF_MEMORY", "STT_FAILED"), "STT_FAILED");
}

TEST(PipelineFailureKindTest, AFatalModuleCodeKeepsItsCodeAndStopsThePipeline) {
  const SoCodedError e("TTS_LEXICON_MISSING", "No lexicon is loaded");
  const auto kind =
      sherpa_onnx::ClassifyPipelineFailure(&e, "TTS_OUT_OF_MEMORY", {"TTS_LEXICON_MISSING"});
  EXPECT_EQ(kind.module_code, "TTS_LEXICON_MISSING");
  EXPECT_TRUE(kind.module_code_fatal);
  EXPECT_TRUE(kind.fatal());
  EXPECT_FALSE(kind.out_of_memory);
  EXPECT_FALSE(kind.provider_failed);
}

TEST(PipelineFailureKindTest, ANonFatalModuleCodeIsKeptButTheNextSegmentStillRuns) {
  const SoCodedError e("TTS_INSTANCE_NOT_FOUND", "no usable TTS engine");
  const auto kind =
      sherpa_onnx::ClassifyPipelineFailure(&e, "TTS_OUT_OF_MEMORY", {"TTS_LEXICON_MISSING"});
  EXPECT_EQ(kind.module_code, "TTS_INSTANCE_NOT_FOUND");
  EXPECT_FALSE(kind.fatal());
}

TEST(PipelineFailureKindTest, AnUncodedFailureNeverYieldsAModuleCodeFromItsMessageText) {
  const std::runtime_error plain("TTS_LEXICON_MISSING: No lexicon is loaded");
  const auto kind =
      sherpa_onnx::ClassifyPipelineFailure(&plain, "TTS_OUT_OF_MEMORY", {"TTS_LEXICON_MISSING"});
  EXPECT_TRUE(kind.module_code.empty());
  EXPECT_FALSE(kind.module_code_fatal);
  EXPECT_FALSE(kind.fatal());
}

// ---- the attempt report travels with the init result ------------------------------
// Nothing is kept per thread: an init that fails before its attempt list never reports
// the attempts of another engine's init that ran earlier on the same thread.

TEST_F(NativeRunExceptionTest, ABrokenKwsModelNeverReportsAnotherEnginesAttempts) {
  // A VAD (the segmentation engine's internal VAD init) whose only provider fails.
  sherpaonnx::VadEngineWrapper vad;
  sherpaonnx::VadEngineConfig cfg;
  cfg.modelType = "silero_vad";
  cfg.modelPath = "/m/silero.onnx";
  cfg.provider = "xnnpack";
  S().createFailSteps = {"xnnpack"};
  const auto vadInit = vad.initialize(cfg);
  ASSERT_FALSE(vadInit.success);
  EXPECT_TRUE(Contains(vadInit.providerReport, "\"kind\":\"provider_failed\""))
      << vadInit.providerReport;

  // Then, on the same thread, KWS with a broken model (no paths): it fails before its list.
  sherpaonnx::KwsEngineWrapper kws;
  const auto kwsInit = kws.initialize(KwsCfg("cpu", false));
  EXPECT_FALSE(kwsInit.success);
  EXPECT_EQ(kwsInit.providerReport, "");  // the bridge: KWS_INIT_FAILED, attempts []
  kws.release();
  vad.release();
}

TEST_F(NativeRunExceptionTest, ASpeakerEmbeddingCacheHitReportsTheSharedExtractorsAttempts) {
  using namespace sherpaonnx::speaker_embedding;
  S().createFailSteps = {"xnnpack"};
  EmbeddingRunnerOptions opts;
  opts.model_path = "/m/shared-titanet.onnx";
  opts.provider = "xnnpack\ncpu";
  SpeakerEmbeddingRunner first;
  ASSERT_TRUE(first.Acquire(opts).ok);
  const std::string created = first.providerReport();
  EXPECT_TRUE(Contains(created, "\"provider\":\"xnnpack\",\"outcome\":\"failed\"")) << created;
  EXPECT_TRUE(Contains(created, "\"provider\":\"cpu\",\"outcome\":\"created\"")) << created;

  const size_t creates = S().createdSteps.size();
  SpeakerEmbeddingRunner second;
  ASSERT_TRUE(second.Acquire(opts).ok);
  EXPECT_EQ(S().createdSteps.size(), creates);  // a cache hit: nothing is created
  EXPECT_EQ(second.providerReport(), created);
  EXPECT_EQ(second.executionProvider(), "cpu");
  second.Release();
  first.Release();
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingLoadsOtherKeysWhileSharingOneCreate) {
  using namespace sherpaonnx::speaker_embedding;
  using namespace std::chrono_literals;
  EmbeddingRunnerOptions a, b;
  a.model_path = "/m/blocked.onnx";
  b.model_path = "/m/independent.onnx";
  std::promise<void> entered, resume, joining;
  auto gate = resume.get_future().share();
  std::atomic<int> creates{0};
  S().beforeEmbeddingCreate = [&](const char* path) {
    if (a.model_path != path) return;
    if (++creates == 1) entered.set_value();
    gate.wait();
  };

  SpeakerEmbeddingRunner first, second, other;
  auto loading = std::async(std::launch::async, [&] { return first.Acquire(a); });
  EXPECT_EQ(entered.get_future().wait_for(5s), std::future_status::ready);
  auto same = std::async(std::launch::async, [&] {
    waitingForExtractor = &joining;
    return second.Acquire(a);
  });
  EXPECT_EQ(joining.get_future().wait_for(5s), std::future_status::ready);
  auto different = std::async(std::launch::async, [&] { return other.Acquire(b); });
  // A global lock across create would block this until the gate opened.
  EXPECT_EQ(different.wait_for(5s), std::future_status::ready);
  EXPECT_EQ(same.wait_for(0s), std::future_status::timeout);
  resume.set_value();
  EXPECT_TRUE(loading.get().ok);
  EXPECT_TRUE(same.get().ok);
  EXPECT_TRUE(different.get().ok);
  EXPECT_EQ(creates.load(), 1);
  EXPECT_EQ(first.providerReport(), second.providerReport());
  first.Release();
  EXPECT_TRUE(second.isReady());
  second.Release();
  EXPECT_TRUE(first.Acquire(a).ok);
  EXPECT_EQ(creates.load(), 2);  // the completed future did not pin the model
}

TEST_F(NativeRunExceptionTest, SpeakerEmbeddingFailedLoadCanBeRetried) {
  using namespace sherpaonnx::speaker_embedding;
  EmbeddingRunnerOptions opts;
  opts.model_path = "/m/retry.onnx";
  SpeakerEmbeddingRunner runner;
  S().create = Throw::kBadAlloc;
  EXPECT_EQ(runner.Acquire(opts).code, kErrOutOfMemory);
  EXPECT_FALSE(runner.isReady());
  EXPECT_FALSE(runner.providerReport().empty());
  S().create = Throw::kNone;
  EXPECT_TRUE(runner.Acquire(opts).ok);
  EXPECT_EQ(S().createdSteps.size(), 2u);
}
