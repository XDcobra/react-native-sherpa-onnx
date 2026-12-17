#include "sherpa-onnx-stt-engine-wrapper.h"
#include "stt_test_init.h"
#include "sherpa-onnx-stt-offline-config.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-online-guard.h"
#include "init/SoEngineRegistry.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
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

// Minimal ONNX ModelProto (one Identity node) that only carries metadata_props.
void PutVarint(std::string& out, uint64_t v) {
  while (v >= 0x80) {
    out.push_back(static_cast<char>((v & 0x7f) | 0x80));
    v >>= 7;
  }
  out.push_back(static_cast<char>(v));
}

void PutBytes(std::string& out, int field, const std::string& data) {
  PutVarint(out, (static_cast<uint64_t>(field) << 3) | 2);
  PutVarint(out, data.size());
  out += data;
}

std::string MetadataOnlyOnnx(
    const std::vector<std::pair<std::string, std::string>>& meta) {
  std::string m;
  PutVarint(m, (1u << 3) | 0);  // ir_version
  PutVarint(m, 8);
  std::string opset;
  PutVarint(opset, (2u << 3) | 0);
  PutVarint(opset, 13);
  PutBytes(m, 8, opset);
  auto value_info = [](const std::string& name) {
    std::string tensor;
    PutVarint(tensor, (1u << 3) | 0);  // elem_type = FLOAT
    PutVarint(tensor, 1);
    std::string type;
    PutBytes(type, 1, tensor);
    std::string vi;
    PutBytes(vi, 1, name);
    PutBytes(vi, 2, type);
    return vi;
  };
  std::string node;
  PutBytes(node, 1, "x");
  PutBytes(node, 2, "y");
  PutBytes(node, 4, "Identity");
  std::string graph;
  PutBytes(graph, 1, node);
  PutBytes(graph, 2, "g");
  PutBytes(graph, 11, value_info("x"));
  PutBytes(graph, 12, value_info("y"));
  PutBytes(m, 7, graph);
  for (const auto& kv : meta) {
    std::string e;
    PutBytes(e, 1, kv.first);
    PutBytes(e, 2, kv.second);
    PutBytes(m, 14, e);
  }
  return m;
}

}  // namespace

// A hotword needs a letter; a letter is an ASCII letter or any non-ASCII character, so a Chinese,
// accented or Cyrillic hotword is valid (a digits-only line still is not).
TEST(SttOfflineHost, HotwordsFileAcceptsNonAsciiLetters) {
  const auto dir = std::filesystem::temp_directory_path() / "sherpa_stt_hotwords_host_test";
  std::filesystem::create_directories(dir);
  auto write = [&](const char* name, const std::string& text) {
    const auto path = (dir / name).string();
    std::ofstream out(path, std::ios::binary);
    out << text;
    return path;
  };
  EXPECT_FALSE(sherpaonnx::ValidateSttHotwordsFile(write("zh.txt", "\xE6\xB7\xB1\xE5\xBA\xA6\xE5\xAD\xA6\xE4\xB9\xA0\n")).has_value());
  EXPECT_FALSE(sherpaonnx::ValidateSttHotwordsFile(write("zh_score.txt", "\xE6\xB7\xB1\xE5\xBA\xA6\xE5\xAD\xA6\xE4\xB9\xA0 :2.5\nM\xC3\xBCller\n")).has_value());
  EXPECT_FALSE(sherpaonnx::ValidateSttHotwordsFile(write("ascii.txt", "hello world\n")).has_value());
  const auto digits = sherpaonnx::ValidateSttHotwordsFile(write("digits.txt", "12345\n"));
  ASSERT_TRUE(digits.has_value());
  EXPECT_NE(digits->find("at least one letter"), std::string::npos) << *digits;
  std::filesystem::remove_all(dir);
}

TEST(SttOfflineHost, NotInitializedUntilCreate) {
  sherpaonnx::SttWrapper stt;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOfflineHost, TranscribeBeforeInitThrows) {
  sherpaonnx::SttWrapper stt;
  std::vector<float> pcm(1600, 0.f);
  EXPECT_THROW(stt.transcribeSamples(pcm, 16000), std::runtime_error);
}

TEST(SttOfflineHost, InitCustomRejectsUnknownType) {
  sherpaonnx::SttWrapper stt;
  sherpaonnx::SttModelPaths paths;
  const auto r = stt_test::InitCustom(stt, "not_a_real_model", paths);
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOfflineHost, InitCustomRejectsMissingPaths) {
  sherpaonnx::SttWrapper stt;
  sherpaonnx::SttModelPaths paths;
  const auto r = stt_test::InitCustom(stt, "whisper", paths);
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(stt.isInitialized());
}

sherpaonnx::SttModelPaths FakeTransducerPaths() {
  sherpaonnx::SttModelPaths paths;
  paths.encoder = "/nonexistent/encoder.onnx";
  paths.decoder = "/nonexistent/decoder.onnx";
  paths.joiner = "/nonexistent/joiner.onnx";
  paths.tokens = "/nonexistent/tokens.txt";
  return paths;
}

TEST(SttOfflineHost, InitCustomRejectsBpeModelingUnitWithoutVocab) {
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt,
      "transducer", FakeTransducerPaths(), false, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
      std::string("bpe"), std::nullopt);
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOfflineHost, InitCustomRejectsUnknownModelingUnit) {
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt,
      "transducer", FakeTransducerPaths(), false, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
      std::string("phone"), std::string("/nonexistent/bpe.vocab"));
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("STT_MODELING_UNIT_INVALID"), std::string::npos)
      << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOfflineHost, InitCustomAcceptsBpeVocabFromPathsForBpeUnit) {
  // bpeVocab in the custom paths satisfies the BPE requirement; init then
  // fails later only because the fake model files do not exist.
  sherpaonnx::SttWrapper stt;
  auto paths = FakeTransducerPaths();
  paths.bpeVocab = "/nonexistent/bpe.vocab";
  const auto r = stt_test::InitCustom(stt,
      "transducer", paths, false, std::nullopt, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt, std::nullopt, std::nullopt, nullptr, nullptr,
      nullptr, nullptr, nullptr, nullptr, std::string("cjkchar+bpe"),
      std::nullopt);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  EXPECT_EQ(r.error.find("STT_MODELING_UNIT_INVALID"), std::string::npos)
      << r.error;
}

// Encoder, decoder and joiner of a fake transducer written to a temp dir; the
// encoder carries the given metadata only.
struct FakeTransducerDir {
  std::filesystem::path dir;
  sherpaonnx::SttModelPaths paths;
  explicit FakeTransducerDir(
      const std::vector<std::pair<std::string, std::string>>& encoderMeta) {
    dir = std::filesystem::temp_directory_path() / "rnso_offline_guard";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto write = [&](const char* name, const std::string& bytes) {
      std::ofstream f(dir / name, std::ios::binary);
      f << bytes;
      return (dir / name).string();
    };
    paths.encoder = write("encoder.onnx", MetadataOnlyOnnx(encoderMeta));
    paths.decoder = write("decoder.onnx", MetadataOnlyOnnx({}));
    paths.joiner = write("joiner.onnx", MetadataOnlyOnnx({}));
    paths.tokens = write("tokens.txt", "<blk> 0\n");
  }
  ~FakeTransducerDir() { std::filesystem::remove_all(dir); }
};

TEST(SttOfflineHost, InitCustomStreamingTransducerIsCodedErrorNotProcessExit) {
  // Upstream would exit(-1) in the offline transducer model on this encoder.
  FakeTransducerDir fake({{"model_type", "zipformer2"},
                          {"comment", "streaming zipformer2"},
                          {"decode_chunk_len", "128"},
                          {"T", "141"}});
  for (const char* type : {"transducer", "nemo_transducer"}) {
    sherpaonnx::SttWrapper stt;
    const auto r = stt_test::InitCustom(stt, type, fake.paths);
    EXPECT_FALSE(r.success) << type;
    EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
    EXPECT_EQ(r.error.find("model is streaming-only; createStt needs an offline model"), 0u)
        << type << ": " << r.error;
    EXPECT_FALSE(stt.isInitialized());
  }
}

TEST(SttOfflineHost, InitCustomNemoStreamingEncoderIsCodedError) {
  FakeTransducerDir fake({{"cache_last_channel_dim1", "24"}});
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt, "nemo_transducer", fake.paths);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
  EXPECT_EQ(r.error.find("model is streaming-only; createStt needs an offline model"), 0u) << r.error;
}

TEST(SttOfflineHost, OfflineGuardPassesEncoderWithoutStreamingMetadata) {
  FakeTransducerDir fake({{"model_type", "zipformer2"}, {"T", "141"}});
  const auto g =
      sherpaonnx::stt::online_guard::GuardTransducerOfflineCompatibility(
          fake.paths, "");
  EXPECT_TRUE(g.passed) << g.error;
}

TEST(SttOfflineHost, OfflineGuardPassesUnreadableEncoder) {
  sherpaonnx::SttModelPaths paths = FakeTransducerPaths();
  EXPECT_TRUE(sherpaonnx::stt::online_guard::GuardTransducerOfflineCompatibility(
                  paths, "")
                  .passed);
}

TEST(SttOfflineHost, OfflineGuardRejectsRealStreamingTransducer) {
  const std::string dir = EnvOrEmpty("SHERPA_STT_STREAMING_TRANSDUCER_DIR");
  if (dir.empty() || !FileExists(dir + "/encoder.onnx")) {
    GTEST_SKIP() << "Set SHERPA_STT_STREAMING_TRANSDUCER_DIR to an extracted "
                    "streaming zipformer transducer (encoder/decoder/joiner/tokens)";
  }
  sherpaonnx::SttModelPaths paths;
  paths.encoder = dir + "/encoder.onnx";
  paths.decoder = dir + "/decoder.onnx";
  paths.joiner = dir + "/joiner.onnx";
  paths.tokens = dir + "/tokens.txt";
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt, "transducer", paths);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
  EXPECT_EQ(r.error.find("model is streaming-only; createStt needs an offline model"), 0u) << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOfflineHost, InitTranscribeWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP()
        << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string modelType = EnvOrEmpty("SHERPA_STT_OFFLINE_TYPE");
  const std::string tokens = EnvOrEmpty("SHERPA_STT_OFFLINE_TOKENS");
  if (modelType.empty() || tokens.empty() || !FileExists(tokens)) {
    GTEST_SKIP() << "Set SHERPA_STT_OFFLINE_TYPE + path env vars "
                     "(e.g. SHERPA_STT_OFFLINE_TOKENS, "
                     "SHERPA_STT_OFFLINE_WHISPER_ENCODER/DECODER)";
  }

  sherpaonnx::SttModelPaths paths;
  paths.tokens = tokens;
  paths.whisperEncoder = EnvOrEmpty("SHERPA_STT_OFFLINE_WHISPER_ENCODER");
  paths.whisperDecoder = EnvOrEmpty("SHERPA_STT_OFFLINE_WHISPER_DECODER");
  paths.encoder = EnvOrEmpty("SHERPA_STT_OFFLINE_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_STT_OFFLINE_DECODER");
  paths.joiner = EnvOrEmpty("SHERPA_STT_OFFLINE_JOINER");
  paths.paraformerModel = EnvOrEmpty("SHERPA_STT_OFFLINE_PARAFORMER");
  paths.ctcModel = EnvOrEmpty("SHERPA_STT_OFFLINE_CTC");

  sherpaonnx::SttWrapper stt;
  const auto init = stt_test::InitCustom(stt, modelType, paths);
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(stt.isInitialized());

  std::vector<float> silence(16000, 0.f);
  const auto result = stt.transcribeSamples(silence, 16000);
  (void)result;

  stt.release();
  EXPECT_FALSE(stt.isInitialized());
}

// The registry with the real model: a held lease makes a re-init answer busy and the engine keeps
// working; a re-init replaces the engine; a failed re-init leaves the id uninitialized (every use
// is kNotFound) and a later init works; a destroy during a lease resolves at once and the engine is
// released when the lease ends. Opt-in like the test above (same env variables).
TEST(SttOfflineHost, ReinitUnderLeasesWithTheRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string modelType = EnvOrEmpty("SHERPA_STT_OFFLINE_TYPE");
  const std::string tokens = EnvOrEmpty("SHERPA_STT_OFFLINE_TOKENS");
  if (modelType.empty() || tokens.empty() || !FileExists(tokens)) {
    GTEST_SKIP() << "Set SHERPA_STT_OFFLINE_TYPE + path env vars (see InitTranscribeWithRealModel)";
  }
  sherpaonnx::SttModelPaths paths;
  paths.tokens = tokens;
  paths.whisperEncoder = EnvOrEmpty("SHERPA_STT_OFFLINE_WHISPER_ENCODER");
  paths.whisperDecoder = EnvOrEmpty("SHERPA_STT_OFFLINE_WHISPER_DECODER");
  paths.encoder = EnvOrEmpty("SHERPA_STT_OFFLINE_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_STT_OFFLINE_DECODER");
  paths.joiner = EnvOrEmpty("SHERPA_STT_OFFLINE_JOINER");
  paths.paraformerModel = EnvOrEmpty("SHERPA_STT_OFFLINE_PARAFORMER");
  paths.ctcModel = EnvOrEmpty("SHERPA_STT_OFFLINE_CTC");

  sherpaonnx::SoEngineRegistry<sherpaonnx::SttWrapper> registry(std::chrono::milliseconds(200));
  const auto load = [&](const sherpaonnx::SttModelPaths& p) {
    return [&modelType, p](sherpaonnx::SttWrapper& engine) {
      return stt_test::InitCustom(engine, modelType, p).success;
    };
  };
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  std::vector<float> silence(16000, 0.f);
  {
    // A held lease: the re-init answers busy after the drain wait and the engine keeps working.
    auto lease = registry.acquire("s");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kBusy);
    EXPECT_TRUE(lease->isInitialized());
    (void)lease->transcribeSamples(silence, 16000);
  }
  const sherpaonnx::SttWrapper* before = registry.acquire("s").get();
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  EXPECT_NE(registry.acquire("s").get(), before);
  // A failed re-init: registered but uninitialized, every use is kNotFound; a later init works.
  sherpaonnx::SttModelPaths missing = paths;
  missing.tokens = "/no/such/tokens.txt";
  EXPECT_EQ(registry.reinit("s", load(missing)), sherpaonnx::SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(registry.registered("s"));
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  EXPECT_FALSE(registry.acquire("s", &status));
  EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  // A destroy during a run resolves at once; the run finishes on its engine.
  {
    auto lease = registry.acquire("s");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.remove("s"), sherpaonnx::SoRegistryStatus::kOk);
    EXPECT_FALSE(registry.acquire("s", &status));
    EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
    EXPECT_TRUE(lease->isInitialized());
    (void)lease->transcribeSamples(silence, 16000);
  }
  EXPECT_FALSE(registry.registered("s"));
}

// An effective option echoes back: hotwords on a transducer run modified_beam_search. Opt-in: a
// real offline transducer (SHERPA_STT_OFFLINE_TYPE=transducer plus its paths) and a hotwords file
// (SHERPA_STT_OFFLINE_HOTWORDS).
TEST(SttOfflineHost, HotwordsEchoTheModifiedBeamSearchDecodingMethod) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string hotwords = EnvOrEmpty("SHERPA_STT_OFFLINE_HOTWORDS");
  const std::string tokens = EnvOrEmpty("SHERPA_STT_OFFLINE_TOKENS");
  if (EnvOrEmpty("SHERPA_STT_OFFLINE_TYPE") != "transducer" || hotwords.empty() || !FileExists(hotwords) ||
      tokens.empty() || !FileExists(tokens)) {
    GTEST_SKIP() << "Set SHERPA_STT_OFFLINE_TYPE=transducer (+ ENCODER/DECODER/JOINER/TOKENS) and "
                    "SHERPA_STT_OFFLINE_HOTWORDS";
  }
  sherpaonnx::SttModelPaths paths;
  paths.tokens = tokens;
  paths.encoder = EnvOrEmpty("SHERPA_STT_OFFLINE_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_STT_OFFLINE_DECODER");
  paths.joiner = EnvOrEmpty("SHERPA_STT_OFFLINE_JOINER");
  sherpaonnx::SttWrapper plain;
  const auto without = stt_test::InitCustom(plain, "transducer", paths);
  ASSERT_TRUE(without.success) << without.error;
  EXPECT_EQ(without.decodingMethod, "greedy_search");
  sherpaonnx::SttWrapper boosted;
  const auto with = stt_test::InitCustom(boosted, "transducer", paths, false, hotwords);
  ASSERT_TRUE(with.success) << with.error;
  EXPECT_EQ(with.decodingMethod, "modified_beam_search");
}

// The attempt list: out of memory ends it and sets the code. The injection point sits inside
// the ladder's build step (the path a real std::bad_alloc from Create takes); a model-less host
// test never reaches a real Create.
TEST(SttOfflineHost, InitOutOfMemoryEndsTheListAndSetsTheCode) {
  sherpaonnx::SetOomInjectionOverride("stt:init");
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt,
      "transducer", FakeTransducerPaths(), false, std::nullopt, std::nullopt,
      std::nullopt, std::string("cpu\ncpu"));
  sherpaonnx::SetOomInjectionOverride(nullptr);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_OUT_OF_MEMORY") << r.error;
  EXPECT_NE(r.error.find("Not enough memory to load the speech-to-text model"), std::string::npos) << r.error;
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  // The list ended at the first attempt.
  EXPECT_EQ(report.find("\"outcome\"", report.find("\"outcome\"") + 1), std::string::npos)
      << report;
  EXPECT_NE(report.find("\"reason\":\"out_of_memory\""), std::string::npos) << report;
}

TEST(SttOfflineHost, AStringProviderIsOneAttemptAndAnUnknownOneIsUnavailable) {
  sherpaonnx::SttWrapper stt;
  const auto r = stt_test::InitCustom(stt,
      "transducer", FakeTransducerPaths(), false, std::nullopt, std::nullopt,
      std::nullopt, std::string("no-such-provider"));
  EXPECT_FALSE(r.success);
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"outcome\":\"unavailable\",\"reason\":\"unknown_provider\""),
            std::string::npos)
      << report;
  EXPECT_NE(report.find("\"kind\":\"provider_failed\""), std::string::npos) << report;
  EXPECT_EQ(report.find("\"provider\":\"cpu\""), std::string::npos) << report;
}

// QNN context binaries in a custom init: the QNN set replaces the ONNX set, every binary must exist.
TEST(SttOfflineHost, InitCustomQnnSetNeedsExistingContextBinaries) {
  sherpaonnx::SttWrapper stt;
  sherpaonnx::SttModelPaths paths;
  paths.qnn.model = "/nonexistent/model.bin";
  paths.tokens = "/nonexistent/tokens.txt";
  const auto r = stt_test::InitCustom(stt, "sense_voice", paths, false, std::nullopt, std::nullopt,
                                      std::nullopt, std::string("qnn"));
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
  EXPECT_NE(r.error.find("qnnModel"), std::string::npos) << r.error;
  EXPECT_TRUE(r.providerReport.empty()) << "nothing was attempted: " << r.providerReport;
}

TEST(SttOfflineHost, InitCustomQnnSetCannotBeMixedWithOnnxFiles) {
  sherpaonnx::SttWrapper stt;
  sherpaonnx::SttModelPaths paths;
  paths.qnn.model = "/nonexistent/model.bin";
  paths.ctcModel = "/nonexistent/model.onnx";
  paths.tokens = "/nonexistent/tokens.txt";
  const auto r = stt_test::InitCustom(stt, "sense_voice", paths);
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("cannot be mixed"), std::string::npos) << r.error;
}
