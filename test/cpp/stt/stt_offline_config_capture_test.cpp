// The offline recognizer config of every model kind, through both init paths (auto-detect:
// SttWrapper::initialize with a stubbed detection; custom: initializeCustom), captured where the
// attempt list hands it to OfflineRecognizer::Create (SHERPAONNX_STT_CAPTURE_CONFIG). Each dump is
// compared with test/fixtures/stt/offline-config-golden.txt. Set SHERPA_STT_CONFIG_GOLDEN_WRITE=1
// to rewrite that file from the current code (then review the diff).
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "stt_test_init.h"
#include "sherpa-onnx-stt-offline-config.h"
#include "sherpa-onnx-model-detect.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace sherpaonnx {
extern const SttDetectResult* g_sttDetectStubResult;
}

namespace {

using sherpa_onnx::cxx::OfflineRecognizerConfig;

void Qnn(std::ostringstream& os, const char* name, const sherpa_onnx::cxx::QnnConfig& q) {
  if (q.backend_lib.empty() && q.context_binary.empty() && q.system_lib.empty() &&
      !q.htp_perf_mode) {
    return;
  }
  os << name << ".qnn=" << q.backend_lib << "|" << q.system_lib << "|" << q.context_binary << "|"
     << (q.htp_perf_mode ? 1 : 0) << "\n";
}

std::string Dump(const OfflineRecognizerConfig& c) {
  std::ostringstream os;
  const auto& m = c.model_config;
  os << "feat=" << c.feat_config.sample_rate << "/" << c.feat_config.feature_dim << "\n";
  os << "transducer=" << m.transducer.encoder << "|" << m.transducer.decoder << "|"
     << m.transducer.joiner << "\n";
  Qnn(os, "transducer", m.transducer.qnn_config);
  os << "paraformer=" << m.paraformer.model << "\n";
  Qnn(os, "paraformer", m.paraformer.qnn_config);
  os << "nemo_ctc=" << m.nemo_ctc.model << "\n";
  Qnn(os, "nemo_ctc", m.nemo_ctc.qnn_config);
  os << "whisper=" << m.whisper.encoder << "|" << m.whisper.decoder << "|" << m.whisper.language
     << "|" << m.whisper.task << "|" << m.whisper.tail_paddings << "|"
     << m.whisper.enable_token_timestamps << "|" << m.whisper.enable_segment_timestamps << "\n";
  Qnn(os, "whisper", m.whisper.qnn_config);
  os << "tdnn=" << m.tdnn.model << "\n";
  os << "tokens=" << m.tokens << "\n";
  os << "num_threads=" << m.num_threads << " debug=" << m.debug << " provider=" << m.provider
     << " model_type=" << m.model_type << "\n";
  os << "modeling_unit=" << m.modeling_unit << " bpe_vocab=" << m.bpe_vocab << "\n";
  os << "telespeech_ctc=" << m.telespeech_ctc << "\n";
  os << "sense_voice=" << m.sense_voice.model << "|" << m.sense_voice.language << "|"
     << m.sense_voice.use_itn << "\n";
  Qnn(os, "sense_voice", m.sense_voice.qnn_config);
  os << "moonshine=" << m.moonshine.preprocessor << "|" << m.moonshine.encoder << "|"
     << m.moonshine.uncached_decoder << "|" << m.moonshine.cached_decoder << "|"
     << m.moonshine.merged_decoder << "|" << m.moonshine.decoder << "\n";
  Qnn(os, "moonshine", m.moonshine.qnn_config);
  os << "fire_red_asr=" << m.fire_red_asr.encoder << "|" << m.fire_red_asr.decoder << "\n";
  os << "dolphin=" << m.dolphin.model << "\n";
  os << "zipformer_ctc=" << m.zipformer_ctc.model << "\n";
  Qnn(os, "zipformer_ctc", m.zipformer_ctc.qnn_config);
  os << "canary=" << m.canary.encoder << "|" << m.canary.decoder << "|" << m.canary.src_lang << "|"
     << m.canary.tgt_lang << "|" << m.canary.use_pnc << "\n";
  os << "wenet_ctc=" << m.wenet_ctc.model << "\n";
  os << "omnilingual=" << m.omnilingual.model << "\n";
  os << "medasr=" << m.medasr.model << "\n";
  os << "funasr_nano=" << m.funasr_nano.encoder_adaptor << "|" << m.funasr_nano.llm << "|"
     << m.funasr_nano.embedding << "|" << m.funasr_nano.tokenizer << "|"
     << m.funasr_nano.system_prompt << "|" << m.funasr_nano.user_prompt << "|"
     << m.funasr_nano.max_new_tokens << "|" << m.funasr_nano.temperature << "|"
     << m.funasr_nano.top_p << "|" << m.funasr_nano.seed << "|" << m.funasr_nano.language << "|"
     << m.funasr_nano.itn << "|" << m.funasr_nano.hotwords << "\n";
  os << "fire_red_asr_ctc=" << m.fire_red_asr_ctc.model << "\n";
  os << "qwen3_asr=" << m.qwen3_asr.conv_frontend << "|" << m.qwen3_asr.encoder << "|"
     << m.qwen3_asr.decoder << "|" << m.qwen3_asr.tokenizer << "|" << m.qwen3_asr.hotwords << "|"
     << m.qwen3_asr.max_total_len << "|" << m.qwen3_asr.max_new_tokens << "|"
     << m.qwen3_asr.temperature << "|" << m.qwen3_asr.top_p << "|" << m.qwen3_asr.seed << "\n";
  os << "cohere_transcribe=" << m.cohere_transcribe.encoder << "|" << m.cohere_transcribe.decoder
     << "|" << m.cohere_transcribe.language << "|" << m.cohere_transcribe.use_punct << "|"
     << m.cohere_transcribe.use_itn << "\n";
  os << "w2v_bert_ctc=" << m.w2v_bert_ctc.model << " kaldi=" << m.kaldi.model_dir << "\n";
  os << "lm=" << c.lm_config.model << "|" << c.lm_config.scale << "\n";
  os << "decoding=" << c.decoding_method << " max_active_paths=" << c.max_active_paths
     << " hotwords_file=" << c.hotwords_file << " hotwords_score=" << c.hotwords_score
     << " rule_fsts=" << c.rule_fsts << " rule_fars=" << c.rule_fars
     << " blank_penalty=" << c.blank_penalty << "\n";
  return os.str();
}

// Every path field set to a distinct fake path; only the selected kind's are read.
sherpaonnx::SttModelPaths AllPaths() {
  sherpaonnx::SttModelPaths p;
  p.encoder = "/m/encoder.onnx";
  p.decoder = "/m/decoder.onnx";
  p.joiner = "/m/joiner.onnx";
  p.paraformerModel = "/m/paraformer.onnx";
  p.ctcModel = "/m/ctc.onnx";
  p.whisperEncoder = "/m/whisper-encoder.onnx";
  p.whisperDecoder = "/m/whisper-decoder.onnx";
  p.tokens = "/m/tokens.txt";
  p.funasrEncoderAdaptor = "/m/funasr-adaptor.onnx";
  p.funasrLlm = "/m/funasr-llm.onnx";
  p.funasrEmbedding = "/m/funasr-embedding.onnx";
  p.funasrTokenizer = "/m/funasr-tokenizer";
  p.qwen3ConvFrontend = "/m/qwen3-conv.onnx";
  p.qwen3Encoder = "/m/qwen3-encoder.onnx";
  p.qwen3Decoder = "/m/qwen3-decoder.onnx";
  p.qwen3Tokenizer = "/m/qwen3-tokenizer";
  p.cohereEncoder = "/m/cohere-encoder.onnx";
  p.cohereDecoder = "/m/cohere-decoder.onnx";
  p.moonshinePreprocessor = "/m/moonshine-pre.onnx";
  p.moonshineEncoder = "/m/moonshine-encoder.onnx";
  p.moonshineUncachedDecoder = "/m/moonshine-uncached.onnx";
  p.moonshineCachedDecoder = "/m/moonshine-cached.onnx";
  p.moonshineMergedDecoder = "/m/moonshine-merged.onnx";
  p.dolphinModel = "/m/dolphin.onnx";
  p.omnilingualModel = "/m/omnilingual.onnx";
  p.medasrModel = "/m/medasr.onnx";
  p.telespeechCtcModel = "/m/telespeech.onnx";
  p.fireRedEncoder = "/m/firered-encoder.onnx";
  p.fireRedDecoder = "/m/firered-decoder.onnx";
  p.canaryEncoder = "/m/canary-encoder.onnx";
  p.canaryDecoder = "/m/canary-decoder.onnx";
  return p;
}

const char* const kOfflineTypes[] = {
    "transducer",  "nemo_transducer", "paraformer",      "nemo_ctc",          "wenet_ctc",
    "sense_voice", "zipformer_ctc",   "whisper",         "funasr_nano",       "qwen3_asr",
    "cohere_transcribe", "fire_red_asr", "moonshine",    "moonshine_v2",      "dolphin",
    "canary",      "omnilingual",     "medasr",          "telespeech_ctc",
};

struct Options {
  bool full = false;
  std::string hotwords;  // a real file, transducer kinds only
  sherpaonnx::SttWhisperOptions whisper;
  sherpaonnx::SttSenseVoiceOptions senseVoice;
  sherpaonnx::SttCanaryOptions canary;
  sherpaonnx::SttFunAsrNanoOptions funasr;
  sherpaonnx::SttQwen3AsrOptions qwen3;
  sherpaonnx::SttCohereTranscribeOptions cohere;
};

Options FullOptions(const std::string& hotwords) {
  Options o;
  o.full = true;
  o.hotwords = hotwords;
  o.whisper = {std::string("de"), std::string("translate"), 7, true, true};
  o.senseVoice = {std::string("zh"), true};
  o.canary = {std::string("en"), std::string("de"), false};
  o.funasr = {std::string("sys"), std::string("user"), 9, 0.5f, 0.25f, 3, std::string("en"), false,
              std::string("x,y")};
  o.qwen3 = {100, 50, 0.5f, 0.75f, 5, std::string("a,b")};
  o.cohere = {std::string("fr"), false, false};
  return o;
}

std::string Capture(bool viaDetect, const std::string& type, const Options& o) {
  std::vector<std::string> dumps;
  sherpaonnx::SttOfflineConfigCaptureForTesting() = [&](const OfflineRecognizerConfig& c) {
    dumps.push_back(Dump(c));
  };
  const bool transducer = type == "transducer" || type == "nemo_transducer";
  const std::optional<std::string> hotwords =
      o.full && transducer ? std::optional<std::string>(o.hotwords) : std::nullopt;
  const std::optional<float> score = o.full ? std::optional<float>(2.5f) : std::nullopt;
  const std::optional<int32_t> threads = o.full ? std::optional<int32_t>(3) : std::nullopt;
  const std::optional<std::string> fsts =
      o.full ? std::optional<std::string>("/r/a.fst") : std::nullopt;
  const std::optional<std::string> fars =
      o.full ? std::optional<std::string>("/r/a.far") : std::nullopt;
  const std::optional<std::string> unit =
      o.full ? std::optional<std::string>("cjkchar") : std::nullopt;
  const auto* wh = o.full ? &o.whisper : nullptr;
  const auto* sv = o.full ? &o.senseVoice : nullptr;
  const auto* ca = o.full ? &o.canary : nullptr;
  const auto* fn = o.full ? &o.funasr : nullptr;
  const auto* qw = o.full ? &o.qwen3 : nullptr;
  const auto* co = o.full ? &o.cohere : nullptr;

  sherpaonnx::SttWrapper stt;
  sherpaonnx::SttInitializeResult r;
  if (viaDetect) {
    sherpaonnx::SttDetectResult detect;
    detect.ok = true;
    detect.selectedKind = sherpaonnx::ParseSttModelType(type);
    detect.paths = AllPaths();
    detect.detectedModels.push_back({type, "/m"});
    sherpaonnx::g_sttDetectStubResult = &detect;
    r = stt_test::InitAuto(stt, "/m", "", std::nullopt, false, hotwords, score, threads,
                       std::string("cpu"), fsts, fars, std::nullopt, wh, sv, ca, fn, qw, co, unit,
                       std::nullopt);
    sherpaonnx::g_sttDetectStubResult = nullptr;
  } else {
    r = stt_test::InitCustom(stt, type, AllPaths(), false, hotwords, score, threads, std::string("cpu"),
                             fsts, fars, std::nullopt, wh, sv, ca, fn, qw, co, unit, std::nullopt);
  }
  sherpaonnx::SttOfflineConfigCaptureForTesting() = nullptr;
  if (dumps.empty()) return "no config: " + r.error + "\n";
  std::string out;
  for (const auto& d : dumps) out += d;
  return out;
}

std::string GoldenPath() {
  return std::string(STT_FIXTURE_DIR) + "/offline-config-golden.txt";
}

std::map<std::string, std::string> ReadGolden() {
  std::map<std::string, std::string> out;
  std::ifstream in(GoldenPath());
  std::string line, key, body;
  while (std::getline(in, line)) {
    if (line.rfind("## ", 0) == 0) {
      if (!key.empty()) out[key] = body;
      key = line.substr(3);
      body.clear();
    } else {
      body += line + "\n";
    }
  }
  if (!key.empty()) out[key] = body;
  return out;
}

}  // namespace

TEST(SttOfflineConfig, EveryKindBuildsTheGoldenConfigThroughBothInitPaths) {
  const auto dir = std::filesystem::temp_directory_path() / "rnso_offline_config_golden";
  std::filesystem::create_directories(dir);
  const std::string hotwords = (dir / "hotwords.txt").string();
  {
    std::ofstream f(hotwords);
    f << "HELLO WORLD\n";
  }
  const Options plain;
  const Options full = FullOptions(hotwords);

  std::map<std::string, std::string> got;
  for (const char* type : kOfflineTypes) {
    for (const auto& scenario : {std::make_pair("plain", &plain), std::make_pair("full", &full)}) {
      for (const bool viaDetect : {true, false}) {
        std::string dump = Capture(viaDetect, type, *scenario.second);
        // The temp directory differs between hosts.
        for (size_t p; (p = dump.find(hotwords)) != std::string::npos;) {
          dump.replace(p, hotwords.size(), "<hotwords>");
        }
        got[std::string(type) + " " + scenario.first + (viaDetect ? " auto" : " custom")] = dump;
      }
    }
  }
  std::filesystem::remove_all(dir);

  const char* write = std::getenv("SHERPA_STT_CONFIG_GOLDEN_WRITE");
  if (write != nullptr && std::string(write) == "1") {
    std::ofstream out(GoldenPath());
    for (const auto& kv : got) out << "## " << kv.first << "\n" << kv.second;
    GTEST_SKIP() << "golden written to " << GoldenPath();
  }
  const auto golden = ReadGolden();
  ASSERT_FALSE(golden.empty()) << "missing " << GoldenPath();
  EXPECT_EQ(golden.size(), got.size());
  for (const auto& kv : got) {
    auto it = golden.find(kv.first);
    ASSERT_NE(it, golden.end()) << kv.first;
    EXPECT_EQ(it->second, kv.second) << kv.first;
  }
}

TEST(SttOfflineConfig, OnlyTheOfflineKindsHaveAConfig) {
  for (const char* type : kOfflineTypes) {
    EXPECT_TRUE(sherpaonnx::OfflineConfigSupportsKind(sherpaonnx::ParseSttModelType(type))) << type;
  }
  EXPECT_FALSE(sherpaonnx::OfflineConfigSupportsKind(sherpaonnx::SttModelKind::kUnknown));
  EXPECT_FALSE(sherpaonnx::OfflineConfigSupportsKind(sherpaonnx::SttModelKind::kToneCtc));
}

// The resolve step asks OfflineConfigSupportsKind; the config build is the authority: for every
// kind of the table the two agree (a kind the build refuses is a kind the resolve step refuses).
TEST(SttOfflineConfig, SupportsKindAgreesWithTheConfigBuild) {
  for (int k = 0; k < 64; ++k) {
    const auto kind = static_cast<sherpaonnx::SttModelKind>(k);
    sherpa_onnx::cxx::OfflineRecognizerConfig config;
    const bool built = !sherpaonnx::FillOfflineModelConfig(kind, sherpaonnx::SttModelPaths{},
                                                           sherpaonnx::SttOfflineConfigOptions{}, &config)
                            .has_value();
    EXPECT_EQ(sherpaonnx::OfflineConfigSupportsKind(kind), built) << k;
  }
}
