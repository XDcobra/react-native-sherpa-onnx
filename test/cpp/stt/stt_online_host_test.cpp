#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "stt_online_test_init.h"
#include "sherpa-onnx-stt-online-guard.h"

#include "init/SoEngineRegistry.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"
#include <cstdlib>
#include <functional>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

// The options the tests set (every other one takes the shared default in ResolveOnlineSttInit).
sherpaonnx::OptionMap TestInitRequest(const std::string& modelType, const std::string& decodingMethod,
                                      const std::string& provider, const std::string& modelingUnit,
                                      const std::string& bpeVocab) {
  using sherpaonnx::OptionValue;
  sherpaonnx::OptionMap q;
  q["modelType"] = OptionValue::String(modelType);
  q["decodingMethod"] = OptionValue::String(decodingMethod);
  q["provider"] = OptionValue::String(provider);
  q["modelingUnit"] = OptionValue::String(modelingUnit);
  q["bpeVocab"] = OptionValue::String(bpeVocab);
  return q;
}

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

struct GraphInput {
  std::string name;
  int elemType;               // 1 = float, 7 = int64, 11 = double
  std::vector<int64_t> dims;  // -1 = dynamic axis
};

// ONNX model with one Identity node per input (x_i -> y_i) and the given metadata.
std::string StatesOnnx(const std::vector<std::pair<std::string, std::string>>& meta,
                       const std::vector<GraphInput>& inputs) {
  std::string m;
  PutVarint(m, (1u << 3) | 0);
  PutVarint(m, 8);
  std::string opset;
  PutVarint(opset, (2u << 3) | 0);
  PutVarint(opset, 13);
  PutBytes(m, 8, opset);
  auto value_info = [](const std::string& name, const GraphInput& in, bool withShape) {
    std::string tensor;
    PutVarint(tensor, (1u << 3) | 0);
    PutVarint(tensor, static_cast<uint64_t>(in.elemType));
    if (withShape) {
      std::string shape;
      for (size_t k = 0; k < in.dims.size(); ++k) {
        const int64_t d = in.dims[k];
        std::string dim;
        if (d < 0) {
          PutBytes(dim, 2, "n" + std::to_string(k));
        } else {
          PutVarint(dim, (1u << 3) | 0);
          PutVarint(dim, static_cast<uint64_t>(d));
        }
        PutBytes(shape, 1, dim);
      }
      PutBytes(tensor, 2, shape);
    }
    std::string type;
    PutBytes(type, 1, tensor);
    std::string vi;
    PutBytes(vi, 1, name);
    PutBytes(vi, 2, type);
    return vi;
  };
  std::string graph;
  for (size_t i = 0; i < inputs.size(); ++i) {
    std::string node;
    PutBytes(node, 1, inputs[i].name);
    PutBytes(node, 2, "out_" + std::to_string(i));
    PutBytes(node, 4, "Identity");
    PutBytes(graph, 1, node);
  }
  PutBytes(graph, 2, "g");
  for (const auto& in : inputs) PutBytes(graph, 11, value_info(in.name, in, true));
  for (size_t i = 0; i < inputs.size(); ++i)
    PutBytes(graph, 12, value_info("out_" + std::to_string(i), inputs[i], false));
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
  const auto r = online_test::InitCustom(stt, paths, TestInitRequest("not_a_real_model", "greedy_search", "cpu", "", ""));
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitCustomRejectsMissingPaths) {
  sherpaonnx::OnlineSttWrapper stt;
  sherpaonnx::OnlineSttModelPaths paths;
  const auto r = online_test::InitCustom(stt, paths, TestInitRequest("transducer", "greedy_search", "cpu", "", ""));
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
  return online_test::InitCustom(stt, paths, TestInitRequest("transducer", "modified_beam_search", "cpu", modelingUnit, bpeVocab));
}

TEST(SttOnlineHost, InitCustomWithAbsentTransducerFilesReportsInitFailure) {
  const auto paths = FakeTransducerPaths();
  sherpaonnx::OnlineSttWrapper stt;
  const auto result = online_test::InitCustom(stt, paths, TestInitRequest("transducer", "", "", "", ""));
  ASSERT_FALSE(result.success);
  const auto failure = sherpaonnx::OnlineSttLoadError(result);
  EXPECT_STREQ(sherpaonnx::kSttCodes.codeFor(failure.kind), "STT_INIT_FAILED");
  EXPECT_EQ(failure.message, "streaming transducer is not compatible with the online recognizer: "
                             "transducer: encoder file not found: " + paths.encoder);
  EXPECT_FALSE(stt.isInitialized());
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
  return online_test::InitAuto(stt, dir.string(), TestInitRequest("transducer", "modified_beam_search", "cpu", modelingUnit, ""));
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
  EXPECT_STREQ(sherpaonnx::kSttCodes.codeFor(sherpaonnx::OnlineSttLoadError(r).kind), "STT_INIT_FAILED");
  EXPECT_EQ(r.error.find("streaming transducer is not compatible with the online recognizer: "), 0u)
      << r.error;
  EXPECT_FALSE(stt.isInitialized());
}

TEST(SttOnlineHost, InitCustomWithUnreadableTransducerFilesReportsInitFailure) {
  const auto dir = MakeFakeTransducerDir("rnso_online_unreadable_transducer", false);
  std::ofstream(dir / "tokens.txt") << "<blk> 0\n";
  sherpaonnx::OnlineSttModelPaths paths;
  paths.encoder = (dir / "encoder.onnx").string();
  paths.decoder = (dir / "decoder.onnx").string();
  paths.joiner = (dir / "joiner.onnx").string();
  paths.tokens = (dir / "tokens.txt").string();

  sherpaonnx::OnlineSttWrapper stt;
  const auto result = InitFakeTransducer(stt, paths, "", "");
  std::filesystem::remove_all(dir);
  ASSERT_FALSE(result.success);
  const auto failure = sherpaonnx::OnlineSttLoadError(result);
  EXPECT_STREQ(sherpaonnx::kSttCodes.codeFor(failure.kind), "STT_INIT_FAILED");
  EXPECT_EQ(failure.message.find("streaming transducer is not compatible with the online recognizer: "
                                 "transducer probe exception: "), 0u) << failure.message;
  EXPECT_NE(failure.message.find(paths.decoder), std::string::npos) << failure.message;
}

TEST(SttOnlineHost, InitCustomWithConfirmedOfflineTransducerReportsDirectionMismatch) {
  const auto dir = MakeFakeTransducerDir("rnso_offline_transducer_in_online_stt", false);
  const auto encoder = dir / "encoder.onnx";
  const auto decoder = dir / "decoder.onnx";
  const auto joiner = dir / "joiner.onnx";
  const auto tokens = dir / "tokens.txt";
  std::ofstream(encoder, std::ios::binary) << StatesOnnx(
      {{"model_type", "zipformer2"}}, {{"x", 1, {-1, -1, 80}}, {"x_lens", 7, {-1}}});
  std::ofstream(decoder, std::ios::binary) << MetadataOnlyOnnx({});
  std::ofstream(joiner, std::ios::binary) << MetadataOnlyOnnx({});
  std::ofstream(tokens) << "<blk> 0\n";
  sherpaonnx::OnlineSttModelPaths paths;
  paths.encoder = encoder.string();
  paths.decoder = decoder.string();
  paths.joiner = joiner.string();
  paths.tokens = tokens.string();

  sherpaonnx::OnlineSttWrapper stt;
  const auto offline = InitFakeTransducer(stt, paths, "", "");
  std::ofstream(joiner, std::ios::binary).put('\0');
  const auto unreadable = InitFakeTransducer(stt, paths, "", "");
  std::filesystem::remove_all(dir);

  EXPECT_FALSE(offline.success);
  EXPECT_EQ(offline.errorCode, "STT_INVALID_ARGUMENT") << offline.error;
  EXPECT_EQ(offline.error.find("model is incompatible with streaming; createStreamingStt needs a streaming model"), 0u)
      << offline.error;
  EXPECT_FALSE(unreadable.success);
  EXPECT_STREQ(sherpaonnx::kSttCodes.codeFor(sherpaonnx::OnlineSttLoadError(unreadable).kind), "STT_INIT_FAILED");
  EXPECT_EQ(unreadable.error.find("streaming transducer is not compatible with the online recognizer: "), 0u)
      << unreadable.error;
}

namespace {
// Runs the transducer guard (encoder = decoder = joiner = one metadata-only ONNX).
sherpaonnx::OnlineSttInitResult InitMetadataOnlyTransducer(
    const std::string& dirName,
    const std::vector<std::pair<std::string, std::string>>& metadata,
    const std::vector<GraphInput>& inputs = {}) {
  const auto dir = std::filesystem::temp_directory_path() / dirName;
  std::filesystem::create_directories(dir);
  const auto onnx = (dir / "m.onnx").string();
  {
    std::ofstream f(onnx, std::ios::binary);
    f << (inputs.empty() ? MetadataOnlyOnnx(metadata) : StatesOnnx(metadata, inputs));
  }
  // A multi-output encoder file must not double as the decoder (more than one decoder output
  // selects the NeMo guard), so the states variant gets a single-output decoder/joiner.
  const auto plain = (dir / "plain.onnx").string();
  {
    std::ofstream f(plain, std::ios::binary);
    f << MetadataOnlyOnnx(metadata);
  }
  { std::ofstream(dir / "tokens.txt") << "<blk> 0\n"; }
  sherpaonnx::OnlineSttModelPaths paths;
  paths.encoder = onnx;
  paths.decoder = inputs.empty() ? onnx : plain;
  paths.joiner = inputs.empty() ? onnx : plain;
  paths.tokens = (dir / "tokens.txt").string();
  sherpaonnx::OnlineSttWrapper stt;
  auto r = InitFakeTransducer(stt, paths, "", "");
  std::filesystem::remove_all(dir);
  return r;
}
}  // namespace

TEST(SttOnlineHost, ZapformerTransducerPassesTheModelTypeGate) {
  // "zapformer" is a known streaming transducer type (upstream #4332): the guard goes on to
  // read its metadata and session shape instead of "unknown transducer encoder model_type".
  const auto r = InitMetadataOnlyTransducer(
      "rnso_online_guard_zapformer",
      {{"model_type", "zapformer"}, {"T", "45"}, {"decode_chunk_len", "32"}});
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.error.find("unknown transducer encoder model_type"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("zapformer encoder: unexpected 1 inputs"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerTransducerWithoutItsMetadataIsCodedError) {
  const auto r = InitMetadataOnlyTransducer("rnso_online_guard_zapformer_meta",
                                            {{"model_type", "zapformer"}, {"T", "45"}});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("decode_chunk_len"), std::string::npos) << r.error;
}

namespace {
const std::vector<std::pair<std::string, std::string>> kZapMeta = {
    {"model_type", "zapformer"}, {"T", "45"}, {"decode_chunk_len", "32"}};
std::vector<std::pair<std::string, std::string>> ZapMetaWith(
    std::vector<std::pair<std::string, std::string>> extra) {
  auto m = kZapMeta;
  for (auto& e : extra) m.push_back(std::move(e));
  return m;
}
GraphInput ZapX() { return {"x", 1, {1, 45, 80}}; }
GraphInput ZapState(const std::string& name, int type = 1,
                    std::vector<int64_t> dims = {-1, 4}) {
  return {name, type, std::move(dims)};
}
}  // namespace

TEST(SttOnlineHost, ZapformerValidStatesPassTheGuard) {
  const auto r = InitMetadataOnlyTransducer(
      "rnso_zap_ok", ZapMetaWith({{"norm_init_stats", "0.5,1.5"}, {"norm_init_len", "2"}}),
      {ZapX(), ZapState("cached_norm_stats_0"), ZapState("cached_norm_len_0", 7)});
  EXPECT_EQ(r.error.find("zapformer encoder"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerGuardReportsTAsTheEncoderChunkSize) {
  const auto dir = std::filesystem::temp_directory_path() / "rnso_zap_chunk";
  std::filesystem::create_directories(dir);
  const auto encoder = (dir / "encoder.onnx").string();
  const auto plain = (dir / "plain.onnx").string();
  {
    std::ofstream f(encoder, std::ios::binary);
    f << StatesOnnx(ZapMetaWith({{"norm_init_stats", "0.5,1.5"}, {"norm_init_len", "2"}}),
                    {ZapX(), ZapState("cached_norm_stats_0"), ZapState("cached_norm_len_0", 7)});
    std::ofstream p(plain, std::ios::binary);
    p << MetadataOnlyOnnx({{"vocab_size", "500"}, {"context_size", "2"}});
  }
  sherpaonnx::SttModelPaths paths;
  paths.encoder = encoder;
  paths.decoder = plain;
  paths.joiner = plain;
  const auto r =
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(paths, /*confirmOffline=*/false);
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(r.passed) << r.error;
  EXPECT_EQ(r.encoderChunkFrames, 45);
}

TEST(SttOnlineHost, ZapformerNormStateWithoutNormInitMetadataIsCodedError) {
  // Metadata-only model: a cached_norm_stats_0 input but no norm_init_stats key at all.
  const auto r = InitMetadataOnlyTransducer(
      "rnso_zap_nokey", kZapMeta,
      {ZapX(), ZapState("cached_norm_stats_0"), ZapState("cache_other")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("'norm_init_stats' has no entry for state cached_norm_stats_0"),
            std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerNormListTooShortIsCodedError) {
  const auto r = InitMetadataOnlyTransducer(
      "rnso_zap_short", ZapMetaWith({{"norm_init_len", "1.0"}}),
      {ZapX(), ZapState("cached_norm_len_0", 7), ZapState("cached_norm_len_1", 7)});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("'norm_init_len' has no entry for state cached_norm_len_1"),
            std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerUnparsableNormListIsCodedError) {
  const auto r = InitMetadataOnlyTransducer(
      "rnso_zap_badlist", ZapMetaWith({{"norm_init_stats", "1.0,abc"}}),
      {ZapX(), ZapState("a"), ZapState("b")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("invalid norm_init_stats"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerWhitespaceOnlyNormListIsCodedErrorLikeUpstream) {
  // Upstream only accepts an empty value as an empty list; "  " and "1, ,2" end in exit(-1).
  auto r = InitMetadataOnlyTransducer("rnso_zap_blank", ZapMetaWith({{"norm_init_stats", "  "}}),
                                      {ZapX(), ZapState("a"), ZapState("b")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("invalid norm_init_stats"), std::string::npos) << r.error;
  r = InitMetadataOnlyTransducer("rnso_zap_blankitem", ZapMetaWith({{"norm_init_len", "1, ,2"}}),
                                 {ZapX(), ZapState("a"), ZapState("b")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("invalid norm_init_len"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerNormListWithOnlyDelimitersIsAnEmptyListLikeUpstream) {
  const auto r = InitMetadataOnlyTransducer("rnso_zap_commas",
                                            ZapMetaWith({{"norm_init_stats", ",,"}}),
                                            {ZapX(), ZapState("a"), ZapState("b")});
  EXPECT_EQ(r.error.find("invalid norm_init_stats"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerStateIndexBeyondNineDigitsIsCodedError) {
  const auto r = InitMetadataOnlyTransducer(
      "rnso_zap_bigidx", kZapMeta,
      {ZapX(), ZapState("cached_norm_stats_12345678901"), ZapState("b")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("index that is too large"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerStateWithoutOrWithTwoDynamicAxesIsCodedError) {
  auto r = InitMetadataOnlyTransducer("rnso_zap_static", kZapMeta,
                                      {ZapX(), ZapState("a", 1, {1, 4}), ZapState("b")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("state a has 0 dynamic axes"), std::string::npos) << r.error;
  r = InitMetadataOnlyTransducer("rnso_zap_twodyn", kZapMeta,
                                 {ZapX(), ZapState("a"), ZapState("b", 1, {-1, -1})});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("state b has 2 dynamic axes"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, ZapformerStateWithUnsupportedElementTypeIsCodedError) {
  const auto r = InitMetadataOnlyTransducer("rnso_zap_double", kZapMeta,
                                            {ZapX(), ZapState("a"), ZapState("b", 11)});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("state b has unsupported element type"), std::string::npos) << r.error;
}

TEST(SttOnlineHost, UnknownTransducerModelTypeStaysRejected) {
  const auto r = InitMetadataOnlyTransducer("rnso_online_guard_unknown",
                                            {{"model_type", "zapformer3"}});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("unknown transducer encoder model_type"), std::string::npos) << r.error;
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
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(paths, /*confirmOffline=*/false);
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
      sherpaonnx::stt::online_guard::GuardTransducerOnlineCompatibility(paths, /*confirmOffline=*/false);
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
  const auto init = online_test::InitCustom(stt, paths, TestInitRequest(modelType, "greedy_search", "cpu", "", ""));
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

// The registry with the real model (see the offline test): busy under a held lease, replace on
// re-init, uninitialized after a failed re-init, a destroy that resolves at once during a lease.
TEST(SttOnlineHost, ReinitUnderLeasesWithTheRealModel) {
  if (!HostInferenceEnabled()) {
    GTEST_SKIP() << "Opt-in inference off (set SHERPA_HOST_INFERENCE=1 to enable)";
  }
  const std::string modelType = EnvOrEmpty("SHERPA_STT_ONLINE_TYPE");
  const std::string tokens = EnvOrEmpty("SHERPA_STT_ONLINE_TOKENS");
  if (modelType.empty() || tokens.empty() || !FileExists(tokens)) {
    GTEST_SKIP() << "Set SHERPA_STT_ONLINE_TYPE + path env vars (see InitStreamDecodeWithRealModel)";
  }
  sherpaonnx::OnlineSttModelPaths paths;
  paths.tokens = tokens;
  paths.encoder = EnvOrEmpty("SHERPA_STT_ONLINE_ENCODER");
  paths.decoder = EnvOrEmpty("SHERPA_STT_ONLINE_DECODER");
  paths.joiner = EnvOrEmpty("SHERPA_STT_ONLINE_JOINER");
  paths.model = EnvOrEmpty("SHERPA_STT_ONLINE_MODEL");

  sherpaonnx::SoEngineRegistry<sherpaonnx::OnlineSttWrapper> registry(std::chrono::milliseconds(200));
  const auto load = [&](const sherpaonnx::OnlineSttModelPaths& p) {
    return [&modelType, p](sherpaonnx::OnlineSttWrapper& engine) {
      return online_test::InitCustom(engine, p, TestInitRequest(modelType, "greedy_search", "cpu", "", "")).success;
    };
  };
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  const auto decodeSilence = [](sherpaonnx::OnlineSttWrapper& engine) {
    ASSERT_TRUE(engine.createStream("host", ""));
    std::vector<float> silence(1600, 0.f);
    engine.acceptWaveform("host", 16000, silence.data(), silence.size());
    while (engine.isReady("host")) engine.decode("host");
    engine.releaseStream("host");
  };
  {
    auto lease = registry.acquire("s");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kBusy);
    EXPECT_TRUE(lease->isInitialized());
    decodeSilence(*lease);
  }
  const sherpaonnx::OnlineSttWrapper* before = registry.acquire("s").get();
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  EXPECT_NE(registry.acquire("s").get(), before);
  sherpaonnx::OnlineSttModelPaths missing = paths;
  missing.tokens = "/no/such/tokens.txt";
  EXPECT_EQ(registry.reinit("s", load(missing)), sherpaonnx::SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(registry.registered("s"));
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  EXPECT_FALSE(registry.acquire("s", &status));
  EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
  ASSERT_EQ(registry.reinit("s", load(paths)), sherpaonnx::SoRegistryStatus::kOk);
  {
    auto lease = registry.acquire("s");
    ASSERT_TRUE(lease);
    EXPECT_EQ(registry.remove("s"), sherpaonnx::SoRegistryStatus::kOk);
    EXPECT_FALSE(registry.acquire("s", &status));
    EXPECT_EQ(status, sherpaonnx::SoRegistryStatus::kNotFound);
    EXPECT_TRUE(lease->isInitialized());
    decodeSilence(*lease);
  }
  EXPECT_FALSE(registry.registered("s"));
}

// The attempt list: out of memory ends it and sets the code (see the offline test).
TEST(SttOnlineHost, InitOutOfMemoryEndsTheListAndSetsTheCode) {
  sherpaonnx::SetOomInjectionOverride("stt:init");
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = online_test::InitCustom(stt, FakeTransducerPaths(), TestInitRequest("paraformer", "greedy_search", "cpu\ncpu", "", ""));
  sherpaonnx::SetOomInjectionOverride(nullptr);
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_OUT_OF_MEMORY") << r.error;
  const std::string report = r.providerReport;
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  // The list ended at the first attempt.
  EXPECT_EQ(report.find("\"outcome\"", report.find("\"outcome\"") + 1), std::string::npos)
      << report;
}

// A whole-number option that is not whole rejects the init (no rounding), naming the option, with
// the invalid-argument code of the shared code row.
TEST(SttOnlineHost, InitRejectsANonWholeNumberOption) {
  for (const char* option : {"maxActivePaths", "numThreads"}) {
    sherpaonnx::OnlineSttWrapper stt;
    auto q = TestInitRequest("transducer", "greedy_search", "cpu", "", "");
    q[option] = sherpaonnx::OptionValue::Number(1.5);
    const auto r = online_test::InitCustom(stt, FakeTransducerPaths(), q);
    EXPECT_FALSE(r.success) << option;
    EXPECT_NE(r.error.find(option), std::string::npos) << r.error;
    EXPECT_NE(r.error.find("must be a whole number"), std::string::npos) << r.error;
    EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.errorCode;
    EXPECT_FALSE(stt.isInitialized());
  }
}

// ---- QNN streaming transducers (Q6) -------------------------------------------------------------
#include "sherpa-onnx-stt-config-capture.h"
#include "sherpa-onnx-online-stt-tail-padding.h"
#include "ort/CoreMlConfig.h"
#include "ort/QnnRuntime.h"
#include "../ort/qnn_runtime_test_utils.h"

namespace {
struct OnlineQnnPack {
  std::filesystem::path dir;
  OnlineQnnPack(const char* name, const std::string& info) {
    dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    for (const char* b : {"encoder.bin", "decoder.bin", "joiner.bin"}) {
      // The stub libQnnSystem reports the first 4 bytes as the SoC id: 57 is SM8650.
      std::ofstream out(dir / b, std::ios::binary);
      const uint32_t soc = 57;
      out.write(reinterpret_cast<const char*>(&soc), 4);
      out << std::string(64, 'x');
    }
    std::ofstream(dir / "tokens.txt") << "<blk> 0\na 1\n";
    if (!info.empty()) std::ofstream(dir / "info.txt") << info;
    sherpa_onnx::SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
    sherpa_onnx::HostFacts f;
    f.platform = sherpa_onnx::HostPlatform::kAndroid;
    f.android_api = 34;
    f.soc_manufacturer = "QTI";
    f.soc_model = "SM8650";
    sherpa_onnx::SetHostFactsForTesting(f);
  }
  ~OnlineQnnPack() {
    sherpa_onnx::SetQnnLibrariesForTesting("", "");
    sherpa_onnx::ClearHostFactsForTesting();
    std::filesystem::remove_all(dir);
  }
  std::string P(const char* n) const { return (dir / n).string(); }
};

std::vector<sherpa_onnx::cxx::OnlineRecognizerConfig> CaptureOnline(
    const std::function<sherpaonnx::OnlineSttInitResult()>& init, sherpaonnx::OnlineSttInitResult* out,
    std::vector<int32_t>* chunkFrames = nullptr) {
  std::vector<sherpa_onnx::cxx::OnlineRecognizerConfig> seen;
  sherpaonnx::SttOnlineConfigCaptureForTesting() = [&](const sherpa_onnx::cxx::OnlineRecognizerConfig& c,
                                                       int32_t frames) {
    seen.push_back(c);
    if (chunkFrames) chunkFrames->push_back(frames);
  };
  *out = init();
  sherpaonnx::SttOnlineConfigCaptureForTesting() = nullptr;
  return seen;
}
}  // namespace

// An init that sets nothing reaches the recognizer with the shared defaults (endpoint detection
// on, rule 2 at 1.4 s), the same on every bridge.
TEST(SttOnlineHost, UnsetInitOptionsReachTheRecognizerWithTheSharedDefaults) {
  OnlineQnnPack pack("rnso_online_defaults_pack", "chunk_size=160ms\n");
  sherpaonnx::OnlineSttModelPaths paths;
  paths.qnn.encoder = pack.P("encoder.bin");
  paths.qnn.decoder = pack.P("decoder.bin");
  paths.qnn.joiner = pack.P("joiner.bin");
  paths.tokens = pack.P("tokens.txt");
  sherpaonnx::OnlineSttInitResult result;
  const auto seen = CaptureOnline([&] {
    sherpaonnx::OnlineSttWrapper stt;
    sherpaonnx::OptionMap request;
    request["modelType"] = sherpaonnx::OptionValue::String("transducer");
    request["provider"] = sherpaonnx::OptionValue::String("qnn");
    return online_test::InitCustom(stt, paths, request);
  }, &result);
  ASSERT_EQ(seen.size(), 1u) << result.error;
  const auto& cfg = seen[0];
  EXPECT_TRUE(cfg.enable_endpoint);
  EXPECT_EQ(cfg.decoding_method, "greedy_search");
  EXPECT_EQ(cfg.max_active_paths, 4);
  EXPECT_FLOAT_EQ(cfg.rule1_min_trailing_silence, 2.4f);
  EXPECT_FLOAT_EQ(cfg.rule2_min_trailing_silence, 1.4f);
  EXPECT_FLOAT_EQ(cfg.rule3_min_utterance_length, 20.f);
  EXPECT_FLOAT_EQ(cfg.hotwords_score, 1.5f);
  EXPECT_EQ(cfg.model_config.num_threads, 1);
}

TEST(SttOnlineHost, QnnStreamingUsesThePreparedDirectory) {
  OnlineQnnPack pack("rnso_online_qnn_dir", "chunk_size=160ms\n");
  sherpa_onnx_test::ScopedQnnRuntime runtime;
  const auto options = runtime.Install(pack.dir);
  const auto prepared = sherpa_onnx::PrepareQnnRuntime(options);
  ASSERT_TRUE(prepared.ok) << prepared.message;
  sherpaonnx::OnlineSttInitResult result;
  const auto seen = CaptureOnline([&] {
    sherpaonnx::OnlineSttWrapper stt;
    return online_test::InitAuto(stt, pack.dir.string(), TestInitRequest("transducer", "greedy_search", "qnn", "", ""));
  }, &result);
  ASSERT_EQ(seen.size(), 1u) << result.error;
  const auto& q = seen.front().model_config.transducer.qnn_config;
  EXPECT_EQ(q.backend_lib, options.lib_dir + "/libQnnHtp.so");
  EXPECT_EQ(q.system_lib, options.lib_dir + "/libQnnSystem.so");
}

TEST(SttOnlineHost, QnnStreamingTransducerAutoAndCustomBuildTheSameConfig) {
  for (const char* type : {"transducer", "nemo_transducer"}) {
    OnlineQnnPack pack("rnso_online_qnn_pack", "chunk_size=160ms\n");
    sherpaonnx::OnlineSttInitResult autoResult, customResult;
    std::vector<int32_t> autoChunk, customChunk;
    const auto a = CaptureOnline([&] {
      sherpaonnx::OnlineSttWrapper stt;
      return online_test::InitAuto(stt, pack.dir.string(), TestInitRequest(type, "greedy_search", "qnn", "", ""));
    }, &autoResult, &autoChunk);
    sherpaonnx::OnlineSttModelPaths paths;
    paths.qnn.encoder = pack.P("encoder.bin");
    paths.qnn.decoder = pack.P("decoder.bin");
    paths.qnn.joiner = pack.P("joiner.bin");
    paths.tokens = pack.P("tokens.txt");
    const auto c = CaptureOnline([&] {
      sherpaonnx::OnlineSttWrapper stt;
      return online_test::InitCustom(stt, paths, TestInitRequest(type, "greedy_search", "qnn", "", ""));
    }, &customResult, &customChunk);
    ASSERT_EQ(a.size(), 1u) << type << ": " << autoResult.error;
    ASSERT_EQ(c.size(), 1u) << type << ": " << customResult.error;
    for (const auto* cfg : {&a[0], &c[0]}) {
      const auto& q = cfg->model_config.transducer.qnn_config;
      EXPECT_EQ(q.context_binary,
                pack.P("encoder.bin") + "," + pack.P("decoder.bin") + "," + pack.P("joiner.bin"));
      EXPECT_EQ(q.backend_lib, QNN_STUB_LIB);
      EXPECT_EQ(q.system_lib, QNN_STUB_LIB);
      EXPECT_TRUE(cfg->model_config.transducer.encoder.empty());
      EXPECT_EQ(cfg->model_config.provider, "qnn");
      EXPECT_EQ(cfg->model_config.model_type, std::string(type) == "nemo_transducer" ? "nemo_transducer" : "");
      EXPECT_EQ(cfg->model_config.tokens, pack.P("tokens.txt"));
    }
    // The tail padding comes from the same files on both paths: 160 ms is 16 frames.
    EXPECT_EQ(autoChunk, (std::vector<int32_t>{16}));
    EXPECT_EQ(customChunk, autoChunk);
    // The host sherpa-onnx has no QNN: create_failed, the process lives on.
    EXPECT_FALSE(autoResult.success);
    EXPECT_NE(autoResult.providerReport.find("create_failed"), std::string::npos) << autoResult.providerReport;
  }
}

TEST(SttOnlineHost, QnnCustomSetNeedsExistingContextBinaries) {
  OnlineQnnPack pack("rnso_online_qnn_missing", "");
  sherpaonnx::OnlineSttModelPaths paths;
  paths.qnn.encoder = pack.P("encoder.bin");
  paths.qnn.decoder = pack.P("missing.bin");
  paths.qnn.joiner = pack.P("joiner.bin");
  paths.tokens = pack.P("tokens.txt");
  sherpaonnx::OnlineSttWrapper stt;
  const auto r = online_test::InitCustom(stt, paths, TestInitRequest("transducer", "greedy_search", "qnn", "", ""));
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
  EXPECT_TRUE(r.providerReport.empty());
}

TEST(SttOnlineHost, QnnStreamingChunkComesFromTheInfoTxtOnBothPaths) {
  // chunk size -> encoder chunk frames: ms / 10; no ms (chunk_size=32) or no info.txt: 0 (0.8 s).
  const std::pair<const char*, int32_t> cases[] = {
      {"chunk_size=1120ms\n", 112}, {"chunk_size_ms=480ms\n", 48}, {"chunk_size=32\n", 0}, {"", 0}};
  for (const auto& [info, frames] : cases) {
    OnlineQnnPack pack("rnso_online_qnn_chunk", info);
    std::vector<int32_t> autoChunk, customChunk;
    sherpaonnx::OnlineSttInitResult ra, rc;
    CaptureOnline([&] {
      sherpaonnx::OnlineSttWrapper stt;
      return online_test::InitAuto(stt, pack.dir.string(), TestInitRequest("transducer", "greedy_search", "qnn", "", ""));
    }, &ra, &autoChunk);
    sherpaonnx::OnlineSttModelPaths paths;
    paths.qnn.encoder = pack.P("encoder.bin");
    paths.qnn.decoder = pack.P("decoder.bin");
    paths.qnn.joiner = pack.P("joiner.bin");
    paths.tokens = pack.P("tokens.txt");
    CaptureOnline([&] {
      sherpaonnx::OnlineSttWrapper stt;
      return online_test::InitCustom(stt, paths, TestInitRequest("transducer", "greedy_search", "qnn", "", ""));
    }, &rc, &customChunk);
    ASSERT_EQ(autoChunk.size(), 1u) << info << ra.error;
    EXPECT_EQ(autoChunk[0], frames) << info;
    EXPECT_EQ(customChunk, autoChunk) << info;
    // The padding the session appends: max(0.8 s, (T + 2) frames).
    EXPECT_EQ(sherpaonnx::OnlineSttTailPadSamples(16000, autoChunk[0]),
              sherpaonnx::OnlineSttTailPadSamples(16000, customChunk[0]));
    if (frames == 112) EXPECT_EQ(sherpaonnx::OnlineSttTailPadSamples(16000, frames), 18240u);
  }
}
