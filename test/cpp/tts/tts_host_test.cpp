#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-lexicon.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <gtest/gtest.h>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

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

sherpaonnx::TtsModelPaths FakeVitsPathsForInvariants() {
  sherpaonnx::TtsModelPaths paths;
  paths.ttsModel = "/nonexistent/vits.onnx";
  paths.tokens = "/nonexistent/tokens.txt";
  return paths;
}

/** A resolved config of `kind` (the engine checks invariants; paths are not opened by it). */
sherpaonnx::TtsEngineConfig ConfigOf(sherpaonnx::TtsModelKind kind, const sherpaonnx::TtsModelPaths& paths) {
  sherpaonnx::TtsEngineConfig config;
  config.kind = kind;
  config.paths = paths;
  config.modelDir = "custom";
  return config;
}

}  // namespace

TEST(TtsHost, NotInitializedUntilCreate) {
  sherpaonnx::TtsWrapper tts;
  EXPECT_FALSE(tts.isInitialized());
}

TEST(TtsHost, GenerateBeforeInitReturnsEmpty) {
  sherpaonnx::TtsWrapper tts;
  const auto audio = tts.generate("hello", 0, 1.0f);
  EXPECT_TRUE(audio.samples.empty());
}

TEST(TtsHost, GenerateBeforeInitSaysWhy) {
  sherpaonnx::TtsWrapper tts;
  const auto audio = tts.generate("hello", 0, 1.0f);
  EXPECT_EQ(audio.errorCode, sherpaonnx::kTtsErrorInstanceNotFound);
  EXPECT_FALSE(audio.errorMessage.empty());

  sherpaonnx::VoiceCloneOptions clone;
  clone.reference_audio = {0.1f, 0.2f};
  clone.reference_sample_rate = 16000;
  clone.reference_text = "hi";
  const auto cloned = tts.generate("hello", 0, 1.0f, clone);
  EXPECT_EQ(cloned.errorCode, sherpaonnx::kTtsErrorInstanceNotFound);

  sherpaonnx::TtsWrapper::AudioResult finalAudio;
  finalAudio.sampleRate = 0;
  const bool ok = tts.generateStream(
      "hello", 0, 1.0f,
      [](const float*, int32_t, float) -> int32_t { return 1; }, clone,
      &finalAudio);
  EXPECT_FALSE(ok);
  EXPECT_EQ(finalAudio.errorCode, sherpaonnx::kTtsErrorInstanceNotFound);
}

TEST(TtsGenerateError, MapsAllocationFailuresToOom) {
  EXPECT_EQ(sherpaonnx::TtsErrorFromException(std::bad_alloc()).code,
            sherpaonnx::kTtsErrorOom);
  // ONNX Runtime reports allocation failures as Ort::Exception (a std::exception).
  const std::runtime_error ort(
      "Failed to allocate memory for requested buffer of size 123456");
  EXPECT_EQ(sherpaonnx::TtsErrorFromException(ort).code, sherpaonnx::kTtsErrorOom);
  EXPECT_TRUE(sherpaonnx::IsAllocationFailureText("std::bad_alloc"));
  // An accelerator's own device-memory error is not process memory: a generate failure.
  EXPECT_FALSE(sherpaonnx::IsAllocationFailureText("CUDA out of memory"));
  EXPECT_EQ(sherpaonnx::TtsErrorFromException(std::runtime_error("CUDA out of memory")).code,
            sherpaonnx::kTtsErrorGenerate);
}

TEST(TtsGenerateError, KeepsOtherExceptionText) {
  const std::runtime_error other("Invalid input shape");
  const auto error = sherpaonnx::TtsErrorFromException(other);
  EXPECT_EQ(error.code, sherpaonnx::kTtsErrorGenerate);
  EXPECT_NE(error.message.find("Invalid input shape"), std::string::npos);
}

TEST(TtsGenerateError, EmptyOutputNamesTheZipvoiceCause) {
  const auto zipvoice =
      sherpaonnx::TtsErrorForEmptyOutput(sherpaonnx::TtsModelKind::kZipvoice);
  EXPECT_EQ(zipvoice.code, sherpaonnx::kTtsErrorEmptyOutput);
  EXPECT_NE(zipvoice.message.find("lexicon"), std::string::npos);
  EXPECT_NE(zipvoice.message.find("too short"), std::string::npos);
  const auto vits =
      sherpaonnx::TtsErrorForEmptyOutput(sherpaonnx::TtsModelKind::kVits);
  EXPECT_EQ(vits.code, sherpaonnx::kTtsErrorEmptyOutput);
  EXPECT_FALSE(vits.message.empty());
}

TEST(TtsLexicon, ZipvoiceLoadsEveryDetectedLexicon) {
  const std::vector<sherpaonnx::model_detect::LexiconCandidate> candidates = {
      {"/m/lexicon.txt", "default"}, {"/m/lexicon-en-us.txt", "en-us"}};
  EXPECT_EQ(sherpaonnx::ResolveTtsLexiconPaths(
                sherpaonnx::TtsModelKind::kZipvoice, candidates),
            "/m/lexicon.txt,/m/lexicon-en-us.txt");
  // An explicit language still picks one file.
  EXPECT_EQ(sherpaonnx::ResolveTtsLexiconPaths(
                sherpaonnx::TtsModelKind::kZipvoice, candidates, "en-us"),
            "/m/lexicon-en-us.txt");
  // Single-lexicon models keep choosing the first file.
  EXPECT_EQ(sherpaonnx::ResolveTtsLexiconPaths(
                sherpaonnx::TtsModelKind::kVits, candidates),
            "/m/lexicon.txt");
  EXPECT_EQ(sherpaonnx::ResolveTtsLexiconPaths(
                sherpaonnx::TtsModelKind::kZipvoice, {}),
            "");
}

TEST(TtsGenerateError, MissingLexiconHasItsOwnCode) {
  const auto error = sherpaonnx::TtsErrorLexiconMissing();
  EXPECT_EQ(error.code, sherpaonnx::kTtsErrorLexiconMissing);
  EXPECT_STREQ(error.code.c_str(), "TTS_LEXICON_MISSING");
  EXPECT_NE(error.message.find("lexicon"), std::string::npos);
  EXPECT_NE(error.code, sherpaonnx::kTtsErrorEmptyOutput);
}

TEST(TtsLexicon, ExplicitLexiconMustFitTheModelType) {
  using sherpaonnx::TtsKindAcceptsSeveralLexicons;
  using sherpaonnx::TtsModelKind;
  using sherpaonnx::ValidateExplicitTtsLexicon;
  // Several lexicons: matcha, kokoro, kitten, zipvoice. VITS loads one.
  for (auto kind : {TtsModelKind::kMatcha, TtsModelKind::kKokoro,
                    TtsModelKind::kKitten, TtsModelKind::kZipvoice}) {
    EXPECT_TRUE(TtsKindAcceptsSeveralLexicons(kind));
    EXPECT_EQ(ValidateExplicitTtsLexicon(kind, "/a.txt,/b.txt"), "");
  }
  EXPECT_FALSE(TtsKindAcceptsSeveralLexicons(TtsModelKind::kVits));
  EXPECT_EQ(ValidateExplicitTtsLexicon(TtsModelKind::kVits, "/a.txt"), "");
  EXPECT_NE(ValidateExplicitTtsLexicon(TtsModelKind::kVits, "/a.txt,/b.txt"), "");
  // Pocket and Supertonic have no lexicon.
  EXPECT_NE(ValidateExplicitTtsLexicon(TtsModelKind::kPocket, "/a.txt"), "");
  EXPECT_NE(ValidateExplicitTtsLexicon(TtsModelKind::kSupertonic, "/a.txt"), "");
  // No explicit lexicon is never an error.
  EXPECT_EQ(ValidateExplicitTtsLexicon(TtsModelKind::kPocket, ""), "");
}

TEST(TtsHost, InitRejectsAnUnknownKind) {
  sherpaonnx::TtsWrapper tts;
  const auto r = tts.initialize(ConfigOf(sherpaonnx::TtsModelKind::kUnknown, {}));
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("kind must be"), std::string::npos) << r.error;
  EXPECT_FALSE(tts.isInitialized());
}

TEST(TtsHost, InitRejectsMissingPaths) {
  sherpaonnx::TtsWrapper tts;
  const auto r = tts.initialize(ConfigOf(sherpaonnx::TtsModelKind::kVits, {}));
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("VITS: missing required paths in the engine config: ttsModel, tokens"), std::string::npos)
      << r.error;
  EXPECT_FALSE(tts.isInitialized());
}

// The resolved config is checked, never clamped: each broken invariant is named.
TEST(TtsHost, ConfigInvariantsNameTheBrokenField) {
  using sherpaonnx::TtsEngineConfigInvariants;
  sherpaonnx::TtsEngineConfig good = ConfigOf(sherpaonnx::TtsModelKind::kVits, FakeVitsPathsForInvariants());
  std::string error;
  EXPECT_TRUE(TtsEngineConfigInvariants(good, &error)) << error;
  struct Row {
    const char* needs;
    void (*apply)(sherpaonnx::TtsEngineConfig*);
  };
  const Row rows[] = {
      {"numThreads >= 1", [](sherpaonnx::TtsEngineConfig* c) { c->numThreads = 0; }},
      {"maxNumSentences >= 1", [](sherpaonnx::TtsEngineConfig* c) { c->maxNumSentences = 0; }},
      {"silenceScale >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = -0.1f; }},
      {"silenceScale >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = std::nanf(""); }},
      {"noiseScale >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->noiseScale = -1.f; }},
      {"noiseScaleW >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->noiseScaleW = -1.f; }},
      {"lengthScale >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->lengthScale = -1.f; }},
      {"a provider", [](sherpaonnx::TtsEngineConfig* c) { c->provider.clear(); }},
  };
  for (const Row& row : rows) {
    sherpaonnx::TtsEngineConfig bad = good;
    row.apply(&bad);
    error.clear();
    EXPECT_FALSE(TtsEngineConfigInvariants(bad, &error)) << row.needs;
    EXPECT_NE(error.find(row.needs), std::string::npos) << error;
    sherpaonnx::TtsWrapper tts;
    EXPECT_FALSE(tts.initialize(bad).success);
  }
}

TEST(TtsHost, ReleaseSafeWhenUninitialized) {
  sherpaonnx::TtsWrapper tts;
  tts.release();
  EXPECT_FALSE(tts.isInitialized());
}

TEST(TtsHost, InitGenerateWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP()
        << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string modelType = EnvOrEmpty("SHERPA_TTS_TYPE");
  if (modelType.empty()) {
    GTEST_SKIP() << "Set SHERPA_TTS_TYPE + path env vars "
                     "(e.g. SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS for vits)";
  }

  sherpaonnx::TtsModelPaths paths;
  paths.ttsModel = EnvOrEmpty("SHERPA_TTS_MODEL");
  paths.tokens = EnvOrEmpty("SHERPA_TTS_TOKENS");
  paths.lexicon = EnvOrEmpty("SHERPA_TTS_LEXICON");
  paths.voices = EnvOrEmpty("SHERPA_TTS_VOICES");
  paths.acousticModel = EnvOrEmpty("SHERPA_TTS_ACOUSTIC");
  paths.vocoder = EnvOrEmpty("SHERPA_TTS_VOCODER");
  paths.encoder = EnvOrEmpty("SHERPA_TTS_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_TTS_DECODER");
  paths.lmFlow = EnvOrEmpty("SHERPA_TTS_LM_FLOW");
  paths.lmMain = EnvOrEmpty("SHERPA_TTS_LM_MAIN");
  paths.textConditioner = EnvOrEmpty("SHERPA_TTS_TEXT_CONDITIONER");
  paths.vocabJson = EnvOrEmpty("SHERPA_TTS_VOCAB_JSON");
  paths.tokenScoresJson = EnvOrEmpty("SHERPA_TTS_TOKEN_SCORES");
  paths.durationPredictor = EnvOrEmpty("SHERPA_TTS_DURATION_PREDICTOR");
  paths.textEncoder = EnvOrEmpty("SHERPA_TTS_TEXT_ENCODER");
  paths.vectorEstimator = EnvOrEmpty("SHERPA_TTS_VECTOR_ESTIMATOR");
  paths.ttsJson = EnvOrEmpty("SHERPA_TTS_JSON");
  paths.unicodeIndexer = EnvOrEmpty("SHERPA_TTS_UNICODE_INDEXER");
  paths.voiceStyle = EnvOrEmpty("SHERPA_TTS_VOICE_STYLE");

  if (modelType == "vits" || modelType == "kokoro" || modelType == "kitten") {
    if (paths.ttsModel.empty() || !FileExists(paths.ttsModel) ||
        paths.tokens.empty() || !FileExists(paths.tokens)) {
      GTEST_SKIP() << "Missing SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS";
    }
  }

  sherpaonnx::TtsWrapper tts;
  sherpaonnx::TtsEngineConfig config = ConfigOf(sherpaonnx::ParseTtsModelType(modelType), paths);
  config.numThreads = 1;
  const auto init = tts.initialize(config);
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(tts.isInitialized());
  EXPECT_GT(tts.getSampleRate(), 0);

  const auto audio = tts.generate("hi", 0, 1.0f);
  (void)audio;

  tts.release();
  EXPECT_FALSE(tts.isInitialized());
}

// ---- the attempt list: out of memory ends it and sets the flag/code ------------------
// The injection point sits inside the ladder's build step, so this runs the same path a real
// std::bad_alloc from OfflineTts::Create takes. A model-less host test never reaches a real Create.

namespace {
struct ScopedOomInjection {
  explicit ScopedOomInjection(const char* spec) {
    sherpaonnx::SetOomInjectionOverride(spec);
  }
  ~ScopedOomInjection() { sherpaonnx::SetOomInjectionOverride(nullptr); }
};

sherpaonnx::TtsModelPaths FakeVitsPaths() {
  sherpaonnx::TtsModelPaths paths;
  paths.ttsModel = "/nonexistent/vits.onnx";
  paths.tokens = "/nonexistent/tokens.txt";
  return paths;
}
}  // namespace

TEST(TtsHost, InitOutOfMemoryEndsTheListAndSetsTheCode) {
  ScopedOomInjection injection("tts:init");
  sherpaonnx::TtsWrapper tts;
  sherpaonnx::TtsEngineConfig config = ConfigOf(sherpaonnx::TtsModelKind::kVits, FakeVitsPaths());
  config.numThreads = 1;
  config.provider = "cpu\ncpu";
  const auto r = tts.initialize(config);
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.outOfMemory) << r.error;
  EXPECT_NE(r.error.find("Not enough memory to load the TTS model"), std::string::npos) << r.error;
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  // The list ended at the first attempt.
  EXPECT_EQ(report.find("\"outcome\"", report.find("\"outcome\"") + 1), std::string::npos)
      << report;
}

TEST(TtsHost, InitFailureWithoutAProviderListReportsOneCpuAttempt) {
  sherpaonnx::TtsWrapper tts;
  const auto r = tts.initialize(ConfigOf(sherpaonnx::TtsModelKind::kVits, FakeVitsPaths()));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.outOfMemory);
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"kind\":\"init_failed\""), std::string::npos) << report;
}
