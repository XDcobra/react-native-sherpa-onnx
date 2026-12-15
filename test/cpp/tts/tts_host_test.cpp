#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-tts-codes.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-lexicon.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"

#include <chrono>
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
  EXPECT_EQ(audio.errorCode, sherpaonnx::kTtsCodes.instanceNotFound);
  EXPECT_FALSE(audio.errorMessage.empty());

  sherpaonnx::VoiceCloneOptions clone;
  clone.reference_audio = {0.1f, 0.2f};
  clone.reference_sample_rate = 16000;
  clone.reference_text = "hi";
  const auto cloned = tts.generate("hello", 0, 1.0f, clone);
  EXPECT_EQ(cloned.errorCode, sherpaonnx::kTtsCodes.instanceNotFound);

  sherpaonnx::TtsWrapper::AudioResult finalAudio;
  finalAudio.sampleRate = 0;
  const bool ok = tts.generateStream(
      "hello", 0, 1.0f,
      [](const float*, int32_t, float) -> int32_t { return 1; }, clone,
      &finalAudio);
  EXPECT_FALSE(ok);
  EXPECT_EQ(finalAudio.errorCode, sherpaonnx::kTtsCodes.instanceNotFound);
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
      {"silenceScale in [0.01, 10]", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = -0.1f; }},
      {"silenceScale in [0.01, 10]", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = 0.f; }},
      {"silenceScale in [0.01, 10]", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = 10.5f; }},
      {"silenceScale in [0.01, 10]", [](sherpaonnx::TtsEngineConfig* c) { c->silenceScale = std::nanf(""); }},
      {"noiseScale >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->noiseScale = -1.f; }},
      {"noiseScaleW >= 0", [](sherpaonnx::TtsEngineConfig* c) { c->noiseScaleW = -1.f; }},
      {"lengthScale > 0", [](sherpaonnx::TtsEngineConfig* c) { c->lengthScale = -1.f; }},
      {"lengthScale > 0", [](sherpaonnx::TtsEngineConfig* c) { c->lengthScale = 0.f; }},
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

// The init level silenceScale is what a generation call without its own value runs with, also on
// the GenerationConfig path (a call with `extra`): multi-sentence text is longer with 3 than 0.2.
// Opt-in like the test above: SHERPA_HOST_INFERENCE=1 SHERPA_TTS_TYPE=vits SHERPA_TTS_MODEL=<model.onnx>
// SHERPA_TTS_TOKENS=<tokens.txt> [SHERPA_TTS_LEXICON=<lexicon.txt>] (a piper pack, e.g. the bundled
// vits-piper-en_US-lessac-low with example/ios/SherpaOnnxExample/tts/lexicon-en-us.txt).
TEST(TtsHost, InitSilenceScaleReachesTheGenerationConfigPath) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  if (EnvOrEmpty("SHERPA_TTS_TYPE") != "vits") {
    GTEST_SKIP() << "Set SHERPA_TTS_TYPE=vits with SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS";
  }
  sherpaonnx::TtsModelPaths paths;
  paths.ttsModel = EnvOrEmpty("SHERPA_TTS_MODEL");
  paths.tokens = EnvOrEmpty("SHERPA_TTS_TOKENS");
  paths.lexicon = EnvOrEmpty("SHERPA_TTS_LEXICON");  // a piper pack takes text through a lexicon
  if (!FileExists(paths.ttsModel) || !FileExists(paths.tokens)) {
    GTEST_SKIP() << "Missing SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS";
  }
  const std::string text = "Hello there. How are you today. I am fine thank you. See you soon. Have a nice day. Goodbye for now.";
  auto lengthWith = [&](float silenceScale) {
    sherpaonnx::TtsWrapper tts;
    sherpaonnx::TtsEngineConfig config = ConfigOf(sherpaonnx::TtsModelKind::kVits, paths);
    config.numThreads = 1;
    config.silenceScale = silenceScale;
    const auto init = tts.initialize(config);
    EXPECT_TRUE(init.success) << init.error;
    // What the bridge builds for a call that sets nothing but `extra`: the init level, not applied by the caller.
    sherpaonnx::VoiceCloneOptions options;
    options.extra["unused"] = "1";
    options.silence_scale = silenceScale;
    options.apply_silence_scale = false;
    const auto audio = tts.generate(text, 0, 1.0f, options);
    EXPECT_FALSE(audio.samples.empty()) << audio.errorMessage;
    tts.release();
    return audio.samples.size();
  };
  const size_t longer = lengthWith(3.0f);
  const size_t shorter = lengthWith(0.2f);
  EXPECT_GT(longer, shorter + 8000) << longer << " vs " << shorter;

  // The plain path (no options), what a call without extra / numSteps / silenceScale runs, and the
  // streaming run with a progress callback (what the Android batch call uses).
  auto plainLengthWith = [&](float silenceScale, bool streaming) {
    sherpaonnx::TtsWrapper tts;
    sherpaonnx::TtsEngineConfig config = ConfigOf(sherpaonnx::TtsModelKind::kVits, paths);
    config.numThreads = 1;
    config.silenceScale = silenceScale;
    const auto init = tts.initialize(config);
    EXPECT_TRUE(init.success) << init.error;
    size_t n = 0;
    if (streaming) {
      sherpaonnx::TtsWrapper::AudioResult finalAudio;
      EXPECT_TRUE(tts.generateStream(text, 0, 1.0f, [](const float*, int32_t, float) -> int32_t { return 1; },
                                     std::optional<sherpaonnx::VoiceCloneOptions>{}, &finalAudio));
      n = finalAudio.samples.size();
    } else {
      n = tts.generate(text, 0, 1.0f).samples.size();
    }
    tts.release();
    return n;
  };
  for (const bool streaming : {false, true}) {
    const size_t plainLonger = plainLengthWith(3.0f, streaming);
    const size_t plainShorter = plainLengthWith(0.2f, streaming);
    EXPECT_GT(plainLonger, plainShorter + 8000)
        << (streaming ? "streaming " : "plain ") << plainLonger << " vs " << plainShorter;
  }
}

// The registry with the real model (opt-in like the tests above; for a piper pack set
// SHERPA_TTS_TYPE=vits SHERPA_TTS_MODEL SHERPA_TTS_TOKENS SHERPA_TTS_LEXICON): busy under a held
// lease with the old engine still answering, replace on re-init, uninitialized after a failed
// re-init, and a destroy that resolves at once while a synthesis holds the engine and lets it finish.
TEST(TtsHost, ReinitAndDestroyUnderLeasesWithTheRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  if (EnvOrEmpty("SHERPA_TTS_TYPE") != "vits") {
    GTEST_SKIP() << "Set SHERPA_TTS_TYPE=vits with SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS";
  }
  sherpaonnx::TtsModelPaths paths;
  paths.ttsModel = EnvOrEmpty("SHERPA_TTS_MODEL");
  paths.tokens = EnvOrEmpty("SHERPA_TTS_TOKENS");
  paths.lexicon = EnvOrEmpty("SHERPA_TTS_LEXICON");
  if (!FileExists(paths.ttsModel) || !FileExists(paths.tokens)) {
    GTEST_SKIP() << "Missing SHERPA_TTS_MODEL / SHERPA_TTS_TOKENS";
  }
  sherpaonnx::SoEngineRegistry<sherpaonnx::TtsWrapper> registry(std::chrono::milliseconds(200));
  const auto load = [](const sherpaonnx::TtsModelPaths& p) {
    return [p](sherpaonnx::TtsWrapper& engine) {
      sherpaonnx::TtsEngineConfig config = ConfigOf(sherpaonnx::TtsModelKind::kVits, p);
      config.numThreads = 1;
      config.acceptsText = !p.lexicon.empty();
      return engine.initialize(config).success;
    };
  };
  ASSERT_EQ(registry.reinit("t", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  {
    auto lease = registry.acquire("t");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.reinit("t", load(paths)), sherpaonnx::SoRegistryStatus::kBusy);
    EXPECT_TRUE(lease->isInitialized());
    EXPECT_GT(lease->getSampleRate(), 0);
  }
  const sherpaonnx::TtsWrapper* before = registry.acquire("t").get();
  ASSERT_EQ(registry.reinit("t", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  EXPECT_NE(registry.acquire("t").get(), before);
  sherpaonnx::TtsModelPaths missing = paths;
  missing.tokens = "/no/such/tokens.txt";
  EXPECT_EQ(registry.reinit("t", load(missing)), sherpaonnx::SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(registry.registered("t"));
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  EXPECT_FALSE(registry.acquire("t", &status));
  EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
  ASSERT_EQ(registry.reinit("t", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  {
    auto lease = registry.acquire("t");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.remove("t"), sherpaonnx::SoRegistryStatus::kOk);
    EXPECT_FALSE(registry.acquire("t", &status));
    EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
    EXPECT_TRUE(lease->isInitialized());  // the synthesis below still runs on a live engine
    const auto audio = lease->generate("Hello there.", 0, 1.0f);
    EXPECT_FALSE(audio.samples.empty()) << audio.errorMessage;
  }
  EXPECT_FALSE(registry.registered("t"));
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
