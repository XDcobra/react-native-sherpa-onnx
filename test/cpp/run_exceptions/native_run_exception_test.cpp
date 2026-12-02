// A C++ exception thrown by the engine (ONNX Runtime Run error, execution
// provider failure, out of memory) must come back from every wrapper as a
// failed result carrying the original text. It must never leave the wrapper:
// from a JNI frame or an Objective-C frame it ends in std::terminate and kills
// the app. The engine is replaced by fake_engine.cpp, which throws on demand.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "speaker-embedding-manager.h"
#include "speaker-embedding-runner.h"
#include "ort/NativeRunGuard.h"
#include "ort/OomInjection.h"
#include "stt/sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "fake_engine.h"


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

namespace {

class NativeRunExceptionTest : public ::testing::Test {
 protected:
  void SetUp() override { fake_engine::Reset(); }
  void TearDown() override {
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

// ---- STT native guard -------------------------------------------------------

TEST_F(NativeRunExceptionTest, SttGuardMapsBadAllocToOutOfMemory) {
  sherpaonnx::SttNativeFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardSttNativeRun(
      &failure, [] { fake_engine::ThrowNow(Throw::kBadAlloc); }));
  EXPECT_EQ(failure.code, sherpaonnx::kSttErrorOutOfMemory);
  EXPECT_EQ(failure.code, "STT_OUT_OF_MEMORY");
  EXPECT_TRUE(Contains(failure.message, "memory")) << failure.message;
}

TEST_F(NativeRunExceptionTest, SttGuardKeepsStdExceptionTextWithoutCode) {
  sherpaonnx::SttNativeFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardSttNativeRun(
      &failure, [] { fake_engine::ThrowNow(Throw::kRuntimeError); }));
  EXPECT_TRUE(failure.code.empty());
  EXPECT_TRUE(Contains(failure.message, fake_engine::kRunMessage)) << failure.message;
}

TEST_F(NativeRunExceptionTest, SttGuardHandlesNonStdException) {
  sherpaonnx::SttNativeFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardSttNativeRun(
      &failure, [] { fake_engine::ThrowNow(Throw::kNonStd); }));
  EXPECT_TRUE(failure.code.empty());
  EXPECT_FALSE(failure.message.empty());
}

TEST_F(NativeRunExceptionTest, SttGuardReportsSuccess) {
  sherpaonnx::SttNativeFailure failure;
  EXPECT_TRUE(sherpaonnx::GuardSttNativeRun(&failure, [] {}));
  EXPECT_TRUE(failure.code.empty());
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
  EXPECT_TRUE(oom.outOfMemory) << oom.error;
  EXPECT_TRUE(Contains(oom.error, "bad_alloc")) << oom.error;
  EXPECT_FALSE(r.outOfMemory);
  S().run = Throw::kNone;
  const auto ok = sep.processMonoSamples(kPcm, 44100);
  EXPECT_TRUE(ok.success) << ok.error;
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
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("CUDA out of memory"));
  // Case-insensitive.
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("STD::BAD_ALLOC"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("Out Of Memory"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("FAILED TO ALLOCATE MEMORY"));
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText(std::string("x: std::bad_alloc")));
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
  sherpaonnx::SttNativeFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardSttNativeRun(
      &failure, [] { fake_engine::ThrowNow(Throw::kOrtBadAllocText); }));
  EXPECT_EQ(failure.code, sherpaonnx::kSttErrorOutOfMemory);
}

TEST_F(NativeRunExceptionTest, PunctuationOutOfMemoryFlag) {
  sherpaonnx::OfflinePunctuationWrapper off;
  S().create = Throw::kBadAlloc;
  const auto init = off.initialize("/m/ct.onnx", 1, "cpu", false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(off.initialize("/m/ct.onnx", 1, "cpu", false).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(off.addPunctuation("hello").outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(off.addPunctuation("hello").outOfMemory);
  sherpaonnx::OnlinePunctuationWrapper on;
  S().run = Throw::kNone;
  ASSERT_TRUE(on.initialize("/m/cnn.onnx", "/m/bpe.vocab", 1, "cpu", false).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(on.addPunctuation("hello world", false).outOfMemory);
}

TEST_F(NativeRunExceptionTest, EnhancementOutOfMemoryFlag) {
  sherpaonnx::EnhancementWrapper enh;
  sherpaonnx::EnhancementModelPaths paths;
  paths.model = "/m/gtcrn.onnx";
  S().create = Throw::kBadAlloc;
  const auto init = enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false).success);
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
  const auto init = tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, "cpu", false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(tagger.initialize("ced", "/m/ced.onnx", "/m/labels.csv", 5, 1, "cpu", false).success);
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
  const auto init = slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, "cpu", false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kNone;
  ASSERT_TRUE(slid.initialize("/m/enc.onnx", "/m/dec.onnx", -1, 1, "cpu", false).success);
  S().run = Throw::kBadAlloc;
  EXPECT_TRUE(slid.compute(kPcm, 16000).outOfMemory);
  S().run = Throw::kRuntimeError;
  EXPECT_FALSE(slid.compute(kPcm, 16000).outOfMemory);
}

TEST_F(NativeRunExceptionTest, KwsAndVadInitOutOfMemoryFlag) {
  sherpaonnx::KwsEngineWrapper kws;
  S().create = Throw::kBadAlloc;
  const auto k = kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1,
                                "cpu", false);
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
  ASSERT_TRUE(kws.initialize("/m/e", "/m/d", "/m/j", "/m/t", "/m/k", 1.f, 0.25f, 1, 4, 1,
                             "cpu", false)
                  .success);
  S().run = Throw::kBadAlloc;
  // Not "keywords cannot be encoded" (false): the caller's guard must see it.
  sherpaonnx::NativeRunFailure failure;
  EXPECT_FALSE(sherpaonnx::GuardNativeRunReport(
      "KWS createStream", &failure, [&] { kws.createStream("s1", "bad keywords"); }));
  EXPECT_TRUE(failure.outOfMemory);
  S().run = Throw::kNone;
  kws.unload();
}

TEST_F(NativeRunExceptionTest, SeparationInitOutOfMemoryFlag) {
  sherpaonnx::SeparationWrapper sep;
  sherpaonnx::SeparationModelPaths paths;
  paths.vocals = "/m/vocals.onnx";
  paths.accompaniment = "/m/accompaniment.onnx";
  S().create = Throw::kBadAlloc;
  const auto init = sep.initializeCustom("spleeter", paths, 1, std::string("cpu"), false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory);
  S().create = Throw::kRuntimeError;
  EXPECT_FALSE(sep.initializeCustom("spleeter", paths, 1, std::string("cpu"), false).outOfMemory);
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
  const auto init = enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false);
  EXPECT_FALSE(init.success);
  EXPECT_TRUE(init.outOfMemory) << init.error;
  unsetenv("SHERPA_ONNX_INJECT_OOM");
  ASSERT_TRUE(enh.initializeCustom("gtcrn", paths, 1, std::string("cpu"), false).success);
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

TEST_F(NativeRunExceptionTest, SttGuardSurvivesAllocationFailureWhileReporting) {
  sherpaonnx::SttNativeFailure failure;
  g_failNewAfterThrow = true;
  bool ok = true;
  EXPECT_NO_THROW(ok = sherpaonnx::GuardSttNativeRun(
                      &failure, [] { throw std::bad_alloc(); }));
  g_failNewAfterThrow = false;
  EXPECT_FALSE(ok);
  EXPECT_EQ(failure.code, sherpaonnx::kSttErrorOutOfMemory);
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
