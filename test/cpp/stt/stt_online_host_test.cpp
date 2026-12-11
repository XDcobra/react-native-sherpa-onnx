#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-online-guard.h"

#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"
#include <cstdlib>
#include <filesystem>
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

// `pairs` Identity nodes (x, y / x1, y1 ...): a model with that many inputs and outputs.
std::string MetadataOnlyOnnx(
    const std::vector<std::pair<std::string, std::string>>& meta, int pairs = 1) {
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
  std::string graph;
  for (int i = 0; i < pairs; ++i) {
    const std::string suffix = i == 0 ? "" : std::to_string(i);
    std::string node;
    PutBytes(node, 1, "x" + suffix);
    PutBytes(node, 2, "y" + suffix);
    PutBytes(node, 4, "Identity");
    PutBytes(graph, 1, node);
  }
  PutBytes(graph, 2, "g");
  for (int i = 0; i < pairs; ++i) {
    const std::string suffix = i == 0 ? "" : std::to_string(i);
    PutBytes(graph, 11, value_info("x" + suffix));
  }
  for (int i = 0; i < pairs; ++i) {
    const std::string suffix = i == 0 ? "" : std::to_string(i);
    PutBytes(graph, 12, value_info("y" + suffix));
  }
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

TEST(SttOnlineHost, NotInitializedUntilCreate) {
  sherpaonnx::OnlineSttWrapper stt;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, CreateStreamBeforeInitFails) {
  sherpaonnx::OnlineSttWrapper stt;
  EXPECT_FALSE(stt.createStream("s1", ""));
}

TEST(SttOnlineHost, InitCustomRejectsUnknownType) {
  sherpaonnx::OnlineSttWrapper stt;
  sherpaonnx::OnlineSttModelPaths paths;
  const auto r = stt.initializeCustom(
      "not_a_real_model", paths, true, "greedy_search", 4, "", 1.5f, 1, "cpu",
      "", "", 0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f, false, 0.f,
      20.f, "", "");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitCustomRejectsMissingPaths) {
  sherpaonnx::OnlineSttWrapper stt;
  sherpaonnx::OnlineSttModelPaths paths;
  const auto r = stt.initializeCustom(
      "transducer", paths, true, "greedy_search", 4, "", 1.5f, 1, "cpu", "",
      "", 0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f, false, 0.f, 20.f,
      "", "");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(stt.isInitialized());
}

sherpaonnx::OnlineSttModelPaths FakeTransducerPaths() {
  sherpaonnx::OnlineSttModelPaths paths;
  paths.encoder = "/nonexistent/encoder.onnx";
  paths.decoder = "/nonexistent/decoder.onnx";
  paths.joiner = "/nonexistent/joiner.onnx";
  paths.tokens = "/nonexistent/tokens.txt";
  return paths;
}

sherpaonnx::OnlineSttInitResult InitFakeTransducer(
    sherpaonnx::OnlineSttWrapper& stt,
    const sherpaonnx::OnlineSttModelPaths& paths,
    const std::string& modelingUnit, const std::string& bpeVocab) {
  return stt.initializeCustom(
      "transducer", paths, true, "modified_beam_search", 4, "", 1.5f, 1,
      "cpu", "", "", 0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f,
      false, 0.f, 20.f, modelingUnit, bpeVocab);
}

TEST(SttOnlineHost, InitCustomRejectsBpeModelingUnitWithoutVocab) {
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = InitFakeTransducer(stt, FakeTransducerPaths(), "bpe", "");
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitCustomRejectsUnknownModelingUnit) {
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = InitFakeTransducer(stt, FakeTransducerPaths(), "phone",
                                    "/nonexistent/bpe.vocab");
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("STT_MODELING_UNIT_INVALID"), std::string::npos)
      << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitCustomUsesBpeVocabFromPathsForBpeUnit) {
  // customConfig bpeVocab satisfies the BPE requirement; init then fails
  // later only because the fake model files do not exist.
  sherpaonnx::OnlineSttWrapper stt;
  auto paths = FakeTransducerPaths();
  paths.bpeVocab = "/nonexistent/bpe.vocab";
  const auto r = InitFakeTransducer(stt, paths, "cjkchar+bpe", "");
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  EXPECT_EQ(r.error.find("STT_MODELING_UNIT_INVALID"), std::string::npos)
      << r.error;
}

// Empty placeholder files: enough for the directory scan, and the missing
// tokens.txt makes sherpa-onnx reject the config before loading any model.
std::filesystem::path MakeFakeTransducerDir(const std::string& name,
                                            bool withBpeVocab) {
  const auto dir = std::filesystem::temp_directory_path() / name;
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  for (const char* f : {"encoder.onnx", "decoder.onnx", "joiner.onnx"}) {
    std::ofstream(dir / f).put('\0');
  }
  if (withBpeVocab) std::ofstream(dir / "bpe.vocab") << "a\t0\n";
  return dir;
}

sherpaonnx::OnlineSttInitResult InitFakeTransducerDir(
    sherpaonnx::OnlineSttWrapper& stt, const std::filesystem::path& dir,
    const std::string& modelingUnit) {
  return stt.initialize(
      dir.string(), "transducer", true, "modified_beam_search", 4, "", 1.5f,
      1, "cpu", "", "", 0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f,
      false, 0.f, 20.f, modelingUnit, "");
}

TEST(SttOnlineHost, InitAutoUsesBpeVocabFoundInModelDir) {
  const auto dir = MakeFakeTransducerDir("sherpa_stt_online_bpe_found", true);
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = InitFakeTransducerDir(stt, dir, "bpe");
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  std::filesystem::remove_all(dir);
}

TEST(SttOnlineHost, InitAutoRejectsBpeUnitWhenModelDirHasNoVocab) {
  const auto dir =
      MakeFakeTransducerDir("sherpa_stt_online_bpe_missing", false);
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = InitFakeTransducerDir(stt, dir, "bpe");
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("STT_BPE_VOCAB_REQUIRED"), std::string::npos) << r.error;
  std::filesystem::remove_all(dir);
}

TEST(SttOnlineHost, UpstreamModelTypeLeavesTransducersToEncoderMetadata) {
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("transducer"), "");
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("nemo_transducer"), "");
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("paraformer"), "paraformer");
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("zipformer2_ctc"),
            "zipformer2");
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("nemo_ctc"), "nemo_ctc");
  EXPECT_EQ(sherpaonnx::OnlineSttUpstreamModelType("tone_ctc"), "t_one");
}

TEST(SttOnlineHost, InitCustomTransducerWithIncompleteEncoderMetadataIsCodedError) {
  // Encoder says zipformer2 but lacks its metadata: upstream would exit(-1).
  const auto dir = std::filesystem::temp_directory_path() / "rnso_online_guard";
  std::filesystem::create_directories(dir);
  const auto onnx = (dir / "m.onnx").string();
  {
    std::ofstream f(onnx, std::ios::binary);
    f << MetadataOnlyOnnx({{"model_type", "zipformer2"}});
  }
  { std::ofstream(dir / "tokens.txt") << "<blk> 0\n"; }
  sherpaonnx::OnlineSttModelPaths paths;
  paths.encoder = onnx;
  paths.decoder = onnx;
  paths.joiner = onnx;
  paths.tokens = (dir / "tokens.txt").string();
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = InitFakeTransducer(stt, paths, "", "");
  std::filesystem::remove_all(dir);
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("not compatible"), std::string::npos) << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, TransducerGuardReportsTheEncoderChunkSize) {
  // The tail padding of a streaming session is sized from T in the encoder metadata.
  const auto dir = std::filesystem::temp_directory_path() / "rnso_online_guard_chunk";
  std::filesystem::create_directories(dir);
  const auto onnx = (dir / "m.onnx").string();
  {
    std::ofstream f(onnx, std::ios::binary);
    f << MetadataOnlyOnnx({{"model_type", "zipformer2"},
                           {"encoder_dims", "192,256"},
                           {"query_head_dims", "32,32"},
                           {"value_head_dims", "12,12"},
                           {"num_heads", "4,4"},
                           {"num_encoder_layers", "2,2"},
                           {"cnn_module_kernels", "31,31"},
                           {"left_context_len", "128,64"},
                           {"T", "141"},
                           {"decode_chunk_len", "128"},
                           {"vocab_size", "500"},
                           {"context_size", "2"}});
  }
  sherpaonnx::SttModelPaths paths;
  paths.encoder = onnx;
  paths.decoder = onnx;
  paths.joiner = onnx;
  const auto r =
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(paths, "");
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(r.passed) << r.error;
  EXPECT_EQ(r.encoderChunkFrames, 141);
}

TEST(SttOnlineHost, NemoTransducerGuardReportsWindowSizeAsTheEncoderChunkSize) {
  const auto dir = std::filesystem::temp_directory_path() / "rnso_online_guard_nemo_chunk";
  std::filesystem::create_directories(dir);
  const auto encoder = (dir / "encoder.onnx").string();
  const auto decoder = (dir / "decoder.onnx").string();
  {
    std::ofstream f(encoder, std::ios::binary);
    f << MetadataOnlyOnnx({{"vocab_size", "1025"},
                           {"window_size", "17"},
                           {"chunk_shift", "16"},
                           {"subsampling_factor", "8"},
                           {"pred_rnn_layers", "1"},
                           {"pred_hidden", "640"},
                           {"cache_last_channel_dim1", "24"},
                           {"cache_last_channel_dim2", "70"},
                           {"cache_last_channel_dim3", "1024"},
                           {"cache_last_time_dim1", "24"},
                           {"cache_last_time_dim2", "1024"},
                           {"cache_last_time_dim3", "8"}});
    std::ofstream d(decoder, std::ios::binary);
    d << MetadataOnlyOnnx({}, 2);  // a NeMo decoder has more than one output
  }
  sherpaonnx::SttModelPaths paths;
  paths.encoder = encoder;
  paths.decoder = decoder;
  paths.joiner = encoder;
  const auto r =
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(paths, "");
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(r.passed) << r.error;
  EXPECT_EQ(r.encoderChunkFrames, 17);
}

TEST(SttOnlineHost, CtcEncoderChunkFramesComeFromTheModelMetadata) {
  const auto dir = std::filesystem::temp_directory_path() / "rnso_online_ctc_chunk";
  std::filesystem::create_directories(dir);
  const auto nemo = (dir / "nemo_ctc.onnx").string();
  const auto zip = (dir / "zipformer2_ctc.onnx").string();
  {
    std::ofstream f(nemo, std::ios::binary);
    f << MetadataOnlyOnnx({{"window_size", "17"}, {"subsampling_factor", "8"}});
    std::ofstream g(zip, std::ios::binary);
    g << MetadataOnlyOnnx({{"T", "45"}, {"decode_chunk_len", "32"}});
  }
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("nemo_ctc", nemo), 17);
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("zipformer2_ctc", zip), 45);
  // The key of the other family is not read; a missing key and other types give 0.
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("zipformer2_ctc", nemo), 0);
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("nemo_ctc", zip), 0);
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("tone_ctc", nemo), 0);
  EXPECT_EQ(sherpaonnx::OnlineSttCtcEncoderChunkFrames("nemo_ctc", (dir / "none.onnx").string()), 0);
  std::filesystem::remove_all(dir);
}

TEST(SttOnlineHost, UnloadSafeWhenUninitialized) {
  sherpaonnx::OnlineSttWrapper stt;
  stt.unload();
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitStreamDecodeWithRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP()
        << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string modelType = EnvOrEmpty("SHERPA_STT_ONLINE_TYPE");
  const std::string tokens = EnvOrEmpty("SHERPA_STT_ONLINE_TOKENS");
  if (modelType.empty() || tokens.empty() || !FileExists(tokens)) {
    GTEST_SKIP() << "Set SHERPA_STT_ONLINE_TYPE + path env vars "
                     "(e.g. SHERPA_STT_ONLINE_TOKENS, "
                     "SHERPA_STT_ONLINE_ENCODER/DECODER/JOINER or "
                     "SHERPA_STT_ONLINE_MODEL for CTC)";
  }

  sherpaonnx::OnlineSttModelPaths paths;
  paths.tokens = tokens;
  paths.encoder = EnvOrEmpty("SHERPA_STT_ONLINE_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_STT_ONLINE_DECODER");
  paths.joiner = EnvOrEmpty("SHERPA_STT_ONLINE_JOINER");
  paths.model = EnvOrEmpty("SHERPA_STT_ONLINE_MODEL");

  sherpaonnx::OnlineSttWrapper stt;
  const auto init = stt.initializeCustom(
      modelType, paths, true, "greedy_search", 4, "", 1.5f, 1, "cpu", "", "",
      0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f, false, 0.f, 20.f,
      "", "");
  ASSERT_TRUE(init.success) << init.error;
  ASSERT_TRUE(stt.isInitialized());
  EXPECT_EQ(stt.getSampleRate(), 16000);

  ASSERT_TRUE(stt.createStream("host", ""));
  std::vector<float> silence(1600, 0.f);
  stt.acceptWaveform("host", 16000, silence.data(), silence.size());
  while (stt.isReady("host")) {
    stt.decode("host");
  }
  const auto result = stt.getResult("host");
  (void)result;

  stt.releaseStream("host");
  stt.unload();
  EXPECT_FALSE(stt.isInitialized());
}

// The attempt list: out of memory ends it and sets the code (see the offline test).
TEST(SttOnlineHost, InitOutOfMemoryEndsTheListAndSetsTheCode) {
  sherpaonnx::SetOomInjectionOverride("stt:init");
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = stt.initializeCustom(
      "paraformer", FakeTransducerPaths(), true, "greedy_search", 4, "", 1.5f, 1,
      "cpu\ncpu", "", "", 0.f, 0.f, false, false, 2.4f, 0.f, true, 1.4f, 0.f, false, 0.f,
      20.f, "", "");
  sherpaonnx::SetOomInjectionOverride(nullptr);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_OUT_OF_MEMORY") << r.error;
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  // The list ended at the first attempt.
  EXPECT_EQ(report.find("\"outcome\"", report.find("\"outcome\"") + 1), std::string::npos)
      << report;
}
