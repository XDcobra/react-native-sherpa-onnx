// A C++ exception thrown by the engine (ONNX Runtime Run error, execution
// provider failure, out of memory) must come back from every wrapper as a
// failed result carrying the original text. It must never leave the wrapper:
// from a JNI frame or an Objective-C frame it ends in std::terminate and kills
// the app. The engine is replaced by fake_engine.cpp, which throws on demand.

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "speaker-embedding-manager.h"
#include "speaker-embedding-runner.h"
#include "ort/CoreMlConfig.h"
#include "ort/NativeRunGuard.h"
#include "ort/ProviderError.h"
#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "fake_engine.h"

using fake_engine::S;
using fake_engine::Throw;

namespace {

class NativeRunExceptionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake_engine::Reset();
    // The ladder plans only providers ONNX Runtime lists; the host build has no
    // XNNPACK / NNAPI, the fake engines take any.
    sherpa_onnx::SetOrtAvailableProvidersForTesting(
        {"CoreMLExecutionProvider", "XnnpackExecutionProvider", "NnapiExecutionProvider",
         "CPUExecutionProvider"});
  }
  void TearDown() override {
    sherpa_onnx::ClearOrtAvailableProvidersForTesting();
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

TEST_F(NativeRunExceptionTest, GuardReportsSuccess) {
  std::string error;
  int ran = 0;
  EXPECT_TRUE(sherpaonnx::GuardNativeRun("Op", &error, [&] { ++ran; }));
  EXPECT_EQ(ran, 1);
  EXPECT_TRUE(error.empty());
}

// ---- offline punctuation (the reported crash) --------------------------------

TEST_F(NativeRunExceptionTest, OfflinePunctuationRunErrorRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize("/m/ct.onnx", 1, "coreml", false).success);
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
  ASSERT_TRUE(punct.initialize("/m/ct.onnx", 1, "cpu", false).success);
  S().run = Throw::kBadAlloc;
  const auto r = punct.addPunctuation("hello");
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, "bad_alloc")) << r.error;
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationNonStdExceptionRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize("/m/ct.onnx", 1, "cpu", false).success);
  S().run = Throw::kNonStd;
  EXPECT_FALSE(punct.addPunctuation("hello").success);
}

TEST_F(NativeRunExceptionTest, OfflinePunctuationCreateErrorRejects) {
  sherpaonnx::OfflinePunctuationWrapper punct;
  S().create = Throw::kRuntimeError;
  const auto r = punct.initialize("/m/ct.onnx", 1, "coreml", false);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_FALSE(punct.isInitialized());
}

// ---- online punctuation -----------------------------------------------------

TEST_F(NativeRunExceptionTest, OnlinePunctuationRunErrorRejects) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  ASSERT_TRUE(punct.initialize("/m/cnn.onnx", "/m/bpe.vocab", 1, "cpu", false).success);
  S().run = Throw::kRuntimeError;
  const auto r = punct.addPunctuation("hello world", false);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
}

TEST_F(NativeRunExceptionTest, OnlinePunctuationCreateErrorRejects) {
  sherpaonnx::OnlinePunctuationWrapper punct;
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(punct.initialize("/m/cnn.onnx", "/m/bpe.vocab", 1, "cpu", false).success);
}

// ---- offline enhancement (the reported crash, dpdfnet8 + CoreML) ------------

TEST_F(NativeRunExceptionTest, OfflineEnhancementRunErrorRejects) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/dpdfnet8.onnx";
  ASSERT_TRUE(enh.initializeCustom("dpdfnet", paths, 1, std::string("coreml"), false).success);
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
  ASSERT_TRUE(enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false).success);
  S().run = Throw::kBadAlloc;
  EXPECT_FALSE(enh.runSamples(kPcm, 16000).error.empty());
}

TEST_F(NativeRunExceptionTest, OfflineEnhancementCreateErrorRejects) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  S().create = Throw::kRuntimeError;
  const auto r = enh.initializeCustom("gtcrn", paths, 1, std::string("coreml"), false);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
}

// ---- VoxLock provider -------------------------------------------------------

TEST_F(NativeRunExceptionTest, VoxLockNeverRunsOnXnnpack) {
  sherpaonnx::EnhancementModelPaths paths;
  paths.enrollModel = "/m/enroll.onnx";
  paths.chunkModel = "/m/chunk.onnx";
  {
    sherpaonnx::EnhancementWrapper enh;
    ASSERT_TRUE(enh.initializeCustom("voxlock", paths, 1, std::string("xnnpack"), false).success);
    EXPECT_EQ(S().denoiserProvider, "cpu");
  }
  {
    sherpaonnx::EnhancementWrapper enh;
    ASSERT_TRUE(enh.initializeCustom("voxlock", paths, 1, std::string("XNNPACK"), false).success);
    EXPECT_EQ(S().denoiserProvider, "cpu");
  }
  {
    sherpaonnx::OnlineEnhancementWrapper enh;
    ASSERT_TRUE(enh.initializeCustom("voxlock", paths, 1, std::string("xnnpack"), false).success);
    EXPECT_EQ(S().denoiserProvider, "cpu");
  }
  {
    // Other providers and other models keep the caller's choice.
    sherpaonnx::EnhancementWrapper enh;
    ASSERT_TRUE(enh.initializeCustom("voxlock", paths, 1, std::string("nnapi"), false).success);
    EXPECT_EQ(S().denoiserProvider, "nnapi");
  }
  {
    sherpaonnx::EnhancementWrapper enh;
    sherpaonnx::EnhancementModelPaths gtcrn;
    gtcrn.model = "/m/gtcrn.onnx";
    ASSERT_TRUE(enh.initializeCustom("gtcrn", gtcrn, 1, std::string("xnnpack"), false).success);
    EXPECT_EQ(S().denoiserProvider, "xnnpack");
  }
}

TEST_F(NativeRunExceptionTest, OnlineEnhancementRunFlushResetReject) {
  sherpaonnx::OnlineEnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  ASSERT_TRUE(enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false).success);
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
  ASSERT_TRUE(tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, "cpu", false).success);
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
  EXPECT_FALSE(tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, "cpu", false).success);
}

// ---- spoken language identification ----------------------------------------

TEST_F(NativeRunExceptionTest, SlidRunErrorRejectsWithoutLeak) {
  sherpaonnx::SpokenLanguageIdWrapper slid;
  ASSERT_TRUE(slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, "cpu", false).success);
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
  EXPECT_FALSE(slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, "cpu", false).success);
}

// ---- keyword spotting and VAD (create) ---------------------------------------

TEST_F(NativeRunExceptionTest, KeywordSpotterCreateErrorRejects) {
  sherpaonnx::KwsEngineWrapper kws;
  S().create = Throw::kRuntimeError;
  const auto r = kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1,
                                "cpu", false);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_FALSE(kws.isInitialized());
}

TEST_F(NativeRunExceptionTest, KeywordStreamCreateErrorReturnsFalse) {
  sherpaonnx::KwsEngineWrapper kws;
  ASSERT_TRUE(kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1,
                             "cpu", false)
                  .success);
  S().run = Throw::kRuntimeError;  // keywords that cannot be encoded throw
  EXPECT_FALSE(kws.createStream("s1", "bad keywords"));
  S().run = Throw::kNone;
  EXPECT_TRUE(kws.createStream("s1", ""));
  kws.unload();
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

// ---- source separation ----------------------------------------------------------

TEST_F(NativeRunExceptionTest, SeparationRunErrorRejects) {
  sherpaonnx::SeparationWrapper sep;
  sherpaonnx::SeparationModelPaths paths;
  paths.vocals = "/m/vocals.onnx";
  paths.accompaniment = "/m/accompaniment.onnx";
  ASSERT_TRUE(sep.initializeCustom("spleeter", paths, 1, std::string("cpu"), false).success);
  S().run = Throw::kRuntimeError;
  const auto r = sep.processMonoSamples(kPcm, 44100);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(Contains(r.error, fake_engine::kRunMessage)) << r.error;
  EXPECT_TRUE(r.stems.empty());
  S().run = Throw::kBadAlloc;
  const auto oom = sep.processMonoSamples(kPcm, 44100);
  EXPECT_FALSE(oom.success);
  EXPECT_TRUE(Contains(oom.error, "SEPARATION_OUT_OF_MEMORY")) << oom.error;
  S().run = Throw::kNone;
  const auto ok = sep.processMonoSamples(kPcm, 44100);
  EXPECT_TRUE(ok.success) << ok.error;
}

// ---- init fallback: a failure forced at each provider step ------------------
// The fake engine reads the step from the provider string the ladder hands
// over (`coreml:<config file>` -> `coreml/<ModelFormat>`), fails Create or the
// warm-up Run there, and records every Create.

namespace {

struct Engine {
  const char* name;
  // Initializes with `provider`; returns {success, executionProvider}.
  std::function<std::pair<bool, std::string>(const std::string&)> init;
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
         auto r = punct.initialize("/m/ct.onnx", 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] { return punct.addPunctuation("hello").errorCode; }, [] { punct.release(); }},
      {"online punctuation",
       [](const std::string& p) {
         auto r = onlinePunct.initialize("/m/cnn.onnx", "/m/bpe.vocab", 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] { return onlinePunct.addPunctuation("hello", false).errorCode; },
       [] { onlinePunct.release(); }},
      {"offline enhancement",
       [](const std::string& p) {
         sherpaonnx::EnhancementModelPaths paths;
         paths.model = "/m/gtcrn.onnx";
         auto r = enh.initializeCustom("gtcrn", paths, 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] { return enh.runSamples(kPcm, 16000).errorCode; }, [] { enh.release(); }},
      {"online enhancement",
       [](const std::string& p) {
         sherpaonnx::EnhancementModelPaths paths;
         paths.model = "/m/gtcrn.onnx";
         auto r = onlineEnh.initializeCustom("gtcrn", paths, 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] { return onlineEnh.runSamples(kPcm, 16000).errorCode; },
       [] { onlineEnh.release(); }},
      {"audio tagging",
       [](const std::string& p) {
         auto r = tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] {
         return tagger.compute(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000).errorCode;
       },
       [] { tagger.release(); }},
      {"language id",
       [](const std::string& p) {
         auto r = slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
       },
       [] {
         return slid.compute(kPcm.data(), static_cast<int32_t>(kPcm.size()), 16000).errorCode;
       },
       [] { slid.release(); }},
      {"keyword spotting",
       [](const std::string& p) {
         auto r = kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1, p,
                                 false);
         return std::make_pair(r.success, r.executionProvider);
       },
       nullptr, [] { kws.unload(); }},
      {"vad",
       [](const std::string& p) {
         sherpaonnx::VadEngineConfig cfg;
         cfg.modelType = "silero_vad";
         cfg.modelPath = "/m/silero.onnx";
         cfg.provider = p;
         auto r = vad.initialize(cfg);
         return std::make_pair(r.success, r.executionProvider);
       },
       nullptr, [] { vad.release(); }},
      {"separation",
       [](const std::string& p) {
         sherpaonnx::SeparationModelPaths paths;
         paths.vocals = "/m/vocals.onnx";
         paths.accompaniment = "/m/acc.onnx";
         auto r = sep.initializeCustom("spleeter", paths, 1, p, false);
         return std::make_pair(r.success, r.executionProvider);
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
         return std::make_pair(st.ok, runner.executionProvider());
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

TEST_F(NativeRunExceptionTest, EveryEngineCpuInitHasOneCreateAndNoWarmUp) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {"cpu"};  // a warm-up on cpu would fail init
    const auto r = e.init("cpu");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"cpu"})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineXnnpackFallsBackToCpuOnWarmUpFailure) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {"xnnpack"};
    const auto r = e.init("xnnpack");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"xnnpack", "cpu"})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineXnnpackCreateFailureFallsBackToCpu) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().createFailSteps = {"xnnpack"};
    const auto r = e.init("xnnpack");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "cpu") << e.name;
    e.release();
  }
}

#if defined(__APPLE__)
TEST_F(NativeRunExceptionTest, EveryEngineCoreMlCreateFailureAtMlProgramUsesNeuralNetwork) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().createFailSteps = {kMlp};
    const auto r = e.init("coreml");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "coreml") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp, kNn})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineCoreMlWarmUpFailureAtMlProgramUsesNeuralNetwork) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {kMlp};
    const auto r = e.init("coreml");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "coreml") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp, kNn})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineCoreMlWarmUpFailuresLandOnCpu) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {kMlp, kNn};
    const auto r = e.init("coreml");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp, kNn, "cpu"})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineCoreMlEveryCreateFailsRejects) {
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().createFailSteps = {kMlp, kNn, "cpu"};
    const auto r = e.init("coreml");
    EXPECT_FALSE(r.first) << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{kMlp, kNn, "cpu"})) << e.name;
    e.release();
  }
}

TEST_F(NativeRunExceptionTest, EveryEngineRunFailureUnderCoreMlIsProviderFailed) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("coreml").first) << e.name;
    S().run = Throw::kRuntimeError;
    const std::string code = e.runErrorCode();
    EXPECT_NE(code.find("_PROVIDER_FAILED"), std::string::npos) << e.name << ": " << code;
    S().run = Throw::kNone;
    e.release();
  }
}
#endif

TEST_F(NativeRunExceptionTest, EveryEngineRunFailureOnCpuKeepsItsCode) {
  for (const Engine& e : AllEngines()) {
    if (!e.runErrorCode) continue;
    fake_engine::Reset();
    ASSERT_TRUE(e.init("cpu").first) << e.name;
    S().run = Throw::kRuntimeError;
    EXPECT_EQ(e.runErrorCode().find("_PROVIDER_FAILED"), std::string::npos) << e.name;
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
    ASSERT_TRUE(e.init("xnnpack").first) << e.name;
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
  ASSERT_TRUE(enh.initializeCustom("gtcrn", paths, 1, std::string("xnnpack"), false).success);
  S().run = Throw::kRuntimeError;
  const auto enhOut = enh.runSamples(std::vector<float>{}, 16000);
  EXPECT_EQ(enhOut.errorCode.find("_PROVIDER_FAILED"), std::string::npos) << enhOut.errorCode;
  enh.release();

  sherpaonnx::AudioTaggingWrapper tagger;
  S().run = Throw::kNone;
  ASSERT_TRUE(tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, "xnnpack", false).success);
  S().run = Throw::kRuntimeError;
  const auto tagOut = tagger.compute(nullptr, 0, 16000);
  EXPECT_EQ(tagOut.errorCode.find("_PROVIDER_FAILED"), std::string::npos) << tagOut.errorCode;
  tagger.release();

  sherpaonnx::SpokenLanguageIdWrapper slid;
  S().run = Throw::kNone;
  ASSERT_TRUE(slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, "xnnpack", false).success);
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
    ASSERT_TRUE(kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1,
                               provider, false)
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
    kws.unload();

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

TEST_F(NativeRunExceptionTest, ProviderOrtDoesNotListRunsAndReportsCpu) {
  // An accelerated provider this ONNX Runtime lacks: the engine is created on cpu
  // (no warm-up) and reports cpu, so a cpu run failure keeps its code.
  sherpa_onnx::SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  for (const Engine& e : AllEngines()) {
    fake_engine::Reset();
    S().runFailSteps = {"cpu"};  // a warm-up would fail
    const auto r = e.init("xnnpack");
    EXPECT_TRUE(r.first) << e.name;
    EXPECT_EQ(r.second, "cpu") << e.name;
    EXPECT_EQ(S().createdSteps, (std::vector<std::string>{"cpu"})) << e.name;
    if (e.runErrorCode) {
      S().runFailSteps.clear();
      S().run = Throw::kRuntimeError;
      EXPECT_EQ(e.runErrorCode().find("_PROVIDER_FAILED"), std::string::npos) << e.name;
      S().run = Throw::kNone;
    }
    e.release();
  }
}
