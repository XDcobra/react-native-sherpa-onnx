#include "sherpa-onnx-vad-engine-wrapper.h"
#include "init/SoEngineRegistry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <fstream>
#include <gtest/gtest.h>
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

bool HaveVadFixture(std::string* model, std::string* modelType) {
  *model = EnvOrEmpty("SHERPA_VAD_MODEL");
  *modelType = EnvOrEmpty("SHERPA_VAD_TYPE");
  if (modelType->empty()) {
    *modelType = "silero_vad";
  }
  if (model->empty()) return false;
  return FileExists(*model);
}

sherpaonnx::VadEngineConfig MakeConfig(const std::string& type,
                                       const std::string& path) {
  sherpaonnx::VadEngineConfig cfg;
  cfg.modelType = type;
  cfg.modelPath = path;
  cfg.sampleRate = 16000;
  cfg.numThreads = 1;
  cfg.provider = "cpu";
  cfg.debug = false;
  cfg.scoreThreshold = 0.5f;
  cfg.minSilenceDurationMs = 250;
  cfg.minSpeechDurationMs = 250;
  cfg.maxSpeechDurationMs = 5000;
  cfg.windowSize = (type == "ten_vad") ? 256 : 512;
  cfg.bufferSizeSeconds = 30.f;
  return cfg;
}

// Reads a 16 kHz mono 16-bit PCM wav (44-byte header or longer: finds the data chunk).
bool ReadWav16(const std::string& path, std::vector<float>* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in.good()) return false;
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  size_t pos = 12;
  while (pos + 8 <= bytes.size()) {
    const uint32_t len = static_cast<uint8_t>(bytes[pos + 4]) |
                         (static_cast<uint8_t>(bytes[pos + 5]) << 8) |
                         (static_cast<uint8_t>(bytes[pos + 6]) << 16) |
                         (static_cast<uint32_t>(static_cast<uint8_t>(bytes[pos + 7])) << 24);
    if (bytes.compare(pos, 4, "data") == 0) {
      const size_t n = std::min<size_t>(len, bytes.size() - pos - 8) / 2;
      out->resize(n);
      for (size_t i = 0; i < n; ++i) {
        int16_t v;
        std::memcpy(&v, bytes.data() + pos + 8 + 2 * i, 2);
        (*out)[i] = static_cast<float>(v) / 32768.f;
      }
      return true;
    }
    pos += 8 + len + (len & 1);
  }
  return false;
}

}  // namespace

TEST(VadHost, FlushPadsOnlyWithoutAnOpenSegmentAndNewInput) {
  EXPECT_TRUE(sherpaonnx::VadFlushNeedsPadWindow(false, 100));
  EXPECT_FALSE(sherpaonnx::VadFlushNeedsPadWindow(true, 100));   // open: the detector adds the tail
  EXPECT_FALSE(sherpaonnx::VadFlushNeedsPadWindow(false, 0));    // nothing new since the last flush
}

TEST(VadHost, SpeechStartingInTheLastPartialWindowIsKeptAndClampedToTheInput) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  std::string model;
  std::string modelType;
  if (!HaveVadFixture(&model, &modelType)) {
    GTEST_SKIP() << "Set SHERPA_VAD_MODEL (optional SHERPA_VAD_TYPE=silero_vad|ten_vad)";
  }
  const std::string wavPath = EnvOrEmpty("SHERPA_VAD_SPEECH_WAV");
  std::vector<float> speech;
  if (wavPath.empty() || !ReadWav16(wavPath, &speech)) {
    GTEST_SKIP() << "Set SHERPA_VAD_SPEECH_WAV (16 kHz mono PCM16 wav with speech)";
  }

  sherpaonnx::VadEngineWrapper vad;
  const auto cfg = MakeConfig(modelType, model);
  ASSERT_TRUE(vad.initialize(cfg).success);
  const int window = vad.windowSize();

  // Whole windows of silence, then speech that ends in a partial window. The detector scores a
  // window only once it holds window_size plus a model overlap of samples, so the last samples
  // are unscored at flush time.
  // Whether it fires depends on the audio, so every 500th offset is tried: some must fire, and
  // no result may ever reach beyond the real input.
  const int partial = window - 1;  // an input that ends inside a window
  int fired = 0;
  // The detector needs several windows of speech before it reports speech, and where that is
  // depends on the audio: try inputs of n whole speech windows plus the partial one. Those that
  // were not confirmed before the flush rely on the padded window.
  for (size_t off = 0; off + 30 * static_cast<size_t>(window) < speech.size(); off += 500) {
    for (size_t n = 1; n <= 24; ++n) {
      const size_t speechLen = n * static_cast<size_t>(window) + partial;
      vad.reset();
      std::vector<float> pcm(static_cast<size_t>(window) * 20, 0.f);
      pcm.insert(pcm.end(), speech.begin() + off, speech.begin() + off + speechLen);
      // Like the offline buffer feed: one call per window, then the partial one.
      for (size_t at = 0; at < pcm.size(); at += static_cast<size_t>(window)) {
        const size_t count = std::min<size_t>(window, pcm.size() - at);
        vad.acceptWaveform(pcm.data() + at, static_cast<int32_t>(count));
      }
      const bool openBeforeFlush = vad.isSpeechDetected();
      vad.flush();
      const auto segments = vad.popSegments();
      for (const auto& seg : segments) {
        EXPECT_GE(seg.startSample, 0);
        EXPECT_LE(seg.endSample, static_cast<int64_t>(pcm.size()))
            << "padding must not leak into positions";
        EXPECT_GT(seg.endSample, seg.startSample);
      }
      if (!segments.empty() && !openBeforeFlush) {
        ++fired;
        EXPECT_EQ(segments.back().endSample, static_cast<int64_t>(pcm.size()));
      }
    }
  }
  EXPECT_GT(fired, 0) << "speech confirmed only by the unscored tail must be scored in a padded window, not dropped";

  // After a reset the padding bookkeeping starts fresh: pure silence yields nothing.
  vad.reset();
  std::vector<float> quiet(static_cast<size_t>(window) * 5 + 100, 0.f);
  vad.acceptWaveform(quiet.data(), static_cast<int32_t>(quiet.size()));
  vad.flush();
  EXPECT_TRUE(vad.popSegments().empty());
  vad.release();
}

TEST(VadHost, InitRejectsEmptyPath) {
  sherpaonnx::VadEngineWrapper vad;
  const auto r = vad.initialize(MakeConfig("silero_vad", ""));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(vad.isInitialized());
}

TEST(VadHost, InitRejectsBadModelType) {
  sherpaonnx::VadEngineWrapper vad;
  const auto r = vad.initialize(MakeConfig("unknown", "/tmp/m.onnx"));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(vad.isInitialized());
}

TEST(VadHost, InitReadsTheModelTypeWithTheKindTableRule) {
  // Mixed case and spacing pass the type check (the failure is the missing file); a wrong type
  // keeps its own message.
  for (const char* type : {"SILERO_VAD", " Ten_Vad "}) {
    sherpaonnx::VadEngineWrapper vad;
    const auto r = vad.initialize(MakeConfig(type, "/no/such/vad.onnx"));
    EXPECT_FALSE(r.success) << type;
    EXPECT_EQ(r.error.find("modelType must be"), std::string::npos) << type << ": " << r.error;
  }
  sherpaonnx::VadEngineWrapper vad;
  const auto bad = vad.initialize(MakeConfig("whisper", "/no/such/vad.onnx"));
  EXPECT_NE(bad.error.find("modelType must be"), std::string::npos);
}

TEST(VadHost, InitRejectsMissingFile) {
  sherpaonnx::VadEngineWrapper vad;
  const auto r =
      vad.initialize(MakeConfig("silero_vad", "/no/such/silero.onnx"));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(vad.isInitialized());
}

TEST(VadHost, InitRejectsAConfigThatBreaksAnInvariant) {
  // The wrapper checks the resolved config instead of clamping it (no model is needed: the check
  // runs first).
  struct Row {
    const char* name;
    void (*change)(sherpaonnx::VadEngineConfig&);
    const char* named;
  };
  const Row rows[] = {
      {"window", [](sherpaonnx::VadEngineConfig& c) { c.windowSize = 0; }, "windowSize"},
      {"rate", [](sherpaonnx::VadEngineConfig& c) { c.sampleRate = 0; }, "sampleRate"},
      {"threads", [](sherpaonnx::VadEngineConfig& c) { c.numThreads = 0; }, "numThreads"},
      {"threshold", [](sherpaonnx::VadEngineConfig& c) { c.scoreThreshold = -0.1f; }, "scoreThreshold"},
      {"duration", [](sherpaonnx::VadEngineConfig& c) { c.minSilenceDurationMs = -1; }, "durations"},
      {"type", [](sherpaonnx::VadEngineConfig& c) { c.modelType = "whisper"; }, "silero_vad or ten_vad"},
      {"path", [](sherpaonnx::VadEngineConfig& c) { c.modelPath.clear(); }, "model"},
  };
  for (const Row& r : rows) {
    sherpaonnx::VadEngineConfig cfg = MakeConfig("silero_vad", "/no/such/silero.onnx");
    r.change(cfg);
    sherpaonnx::VadEngineWrapper vad;
    const auto init = vad.initialize(cfg);
    EXPECT_FALSE(init.success) << r.name;
    EXPECT_NE(init.error.find(r.named), std::string::npos) << r.name << ": " << init.error;
    EXPECT_TRUE(init.providerReport.empty()) << r.name;  // rejected before any attempt
  }
}

TEST(VadHost, FailedFirstInitRegistersNothing) {
  sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> registry;
  sherpaonnx::VadEngineInitializeResult init;
  const auto status = registry.reinit("v", [&](sherpaonnx::VadEngineWrapper& engine) {
    init = engine.initialize(MakeConfig("silero_vad", "/no/such/silero.onnx"));
    return init.success;
  });
  EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kLoadFailed);
  EXPECT_FALSE(init.outOfMemory);
  EXPECT_FALSE(registry.registered("v"));
}

TEST(VadHost, ReinitUnderLeasesWithTheRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  std::string model;
  std::string modelType;
  if (!HaveVadFixture(&model, &modelType)) {
    GTEST_SKIP() << "Set SHERPA_VAD_MODEL (optional SHERPA_VAD_TYPE=silero_vad|ten_vad)";
  }
  sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> registry(std::chrono::milliseconds(200));
  auto load = [&](const std::string& path, int32_t window) {
    return [path, modelType, window](sherpaonnx::VadEngineWrapper& engine) {
      sherpaonnx::VadEngineConfig cfg = MakeConfig(modelType, path);
      cfg.windowSize = window;
      return engine.initialize(cfg).success;
    };
  };
  const int32_t window = modelType == "ten_vad" ? 256 : 512;
  ASSERT_EQ(registry.reinit("v", load(model, window)), sherpaonnx::SoRegistryStatus::kOk);
  {
    // A held lease: the re-init answers busy after the drain wait and the engine keeps working.
    auto lease = registry.acquire("v");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.reinit("v", load(model, window)), sherpaonnx::SoRegistryStatus::kBusy);
    std::vector<float> silence(static_cast<size_t>(window) * 4, 0.f);
    lease->acceptWaveform(silence.data(), static_cast<int32_t>(silence.size()));
    EXPECT_TRUE(lease->isInitialized());
    EXPECT_FALSE(lease->isSpeechDetected());
  }
  // A re-init replaces the engine (silero v5 takes only a 512 window at 16 kHz, so the same
  // config); a failed re-init leaves the id uninitialized.
  const sherpaonnx::VadEngineWrapper* before = registry.acquire("v").get();
  ASSERT_EQ(registry.reinit("v", load(model, window)), sherpaonnx::SoRegistryStatus::kOk);
  {
    auto replaced = registry.acquire("v");
    ASSERT_TRUE(replaced);
    EXPECT_NE(replaced.get(), before);
    EXPECT_EQ(replaced->windowSize(), window);
  }
  EXPECT_EQ(registry.reinit("v", load("/no/such/silero.onnx", window)), sherpaonnx::SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(registry.registered("v"));
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  EXPECT_FALSE(registry.acquire("v", &status));
  EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
  // A later init of the same id works.
  ASSERT_EQ(registry.reinit("v", load(model, window)), sherpaonnx::SoRegistryStatus::kOk);
  EXPECT_TRUE(registry.acquire("v")->isInitialized());
  EXPECT_EQ(registry.remove("v"), sherpaonnx::SoRegistryStatus::kOk);
}

TEST(VadHost, AcceptBeforeInitIsNoOp) {
  sherpaonnx::VadEngineWrapper vad;
  std::vector<float> pcm(512, 0.f);
  vad.acceptWaveform(pcm.data(), static_cast<int32_t>(pcm.size()));
  EXPECT_FALSE(vad.isSpeechDetected());
  EXPECT_TRUE(vad.popSegments().empty());
}

TEST(VadHost, InitAcceptFlushPopWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  std::string model;
  std::string modelType;
  if (!HaveVadFixture(&model, &modelType)) {
    GTEST_SKIP() << "Set SHERPA_VAD_MODEL (optional SHERPA_VAD_TYPE=silero_vad|ten_vad)";
  }

  sherpaonnx::VadEngineWrapper vad;
  const auto init = vad.initialize(MakeConfig(modelType, model));
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(vad.isInitialized());

  const int window = vad.windowSize();
  std::vector<float> silence(static_cast<size_t>(window), 0.f);
  std::vector<float> noise(static_cast<size_t>(window), 0.05f);
  for (int i = 0; i < 20; ++i) {
    vad.acceptWaveform(silence.data(), window);
  }
  for (int i = 0; i < 40; ++i) {
    vad.acceptWaveform(noise.data(), window);
  }
  for (int i = 0; i < 20; ++i) {
    vad.acceptWaveform(silence.data(), window);
  }
  vad.flush();
  // May or may not emit segments depending on model/thresholds; ensure no crash.
  (void)vad.popSegments();
  (void)vad.isSpeechDetected();

  vad.release();
  EXPECT_FALSE(vad.isInitialized());
}
