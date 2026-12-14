// QNN engine wiring of the offline recognizer (Q6): the config each attempt hands to
// OfflineRecognizer::Create for a QNN role group, through the custom and the auto-detect init.
// The host sherpa-onnx has no QNN implementation: a qnn attempt that passes the pre-check reaches
// sherpa-onnx's "rebuild with QNN" fatal, which throws (SHERPA_ONNX_THROW_ON_FATAL) and ends as
// failed / create_failed with the process alive.
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-config-capture.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-model-detect.h"
#include "ort/CoreMlConfig.h"
#include "ort/QnnRuntime.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#ifndef QNN_STUB_LIB
#error "QNN_STUB_LIB must be defined"
#endif

namespace sherpaonnx {
extern const SttDetectResult* g_sttDetectStubResult;
}

namespace {

namespace fs = std::filesystem;
using sherpa_onnx::cxx::OfflineRecognizerConfig;
using sherpa_onnx::cxx::QnnConfig;

struct QnnHost {
  fs::path dir;
  QnnHost() {
    dir = fs::temp_directory_path() / "rnso_qnn_engine";
    fs::remove_all(dir);
    fs::create_directories(dir);
    sherpa_onnx::SetQnnLibrariesForTesting(QNN_STUB_LIB, QNN_STUB_LIB);
  }
  ~QnnHost() {
    sherpa_onnx::SetQnnLibrariesForTesting("", "");
    sherpa_onnx::ClearHostFactsForTesting();
    fs::remove_all(dir);
  }
  std::string File(const std::string& name, const std::string& content = "x") {
    std::ofstream(dir / name, std::ios::binary) << content;
    return (dir / name).string();
  }
};

/** The QNN set of `kind`, every role a real file. */
sherpaonnx::SttModelPaths QnnSet(QnnHost& h, sherpaonnx::SttModelKind kind) {
  sherpaonnx::SttModelPaths p;
  for (auto role : sherpaonnx::SttQnnRoles(kind)) {
    sherpaonnx::SttQnnRolePath(p.qnn, role) = h.File(sherpaonnx::SttQnnRoleFileName(role));
  }
  p.tokens = h.File("tokens.txt", "<blk> 0\na 1\n");
  return p;
}

std::vector<OfflineRecognizerConfig> CaptureCustom(const std::string& type,
                                                   const sherpaonnx::SttModelPaths& paths,
                                                   const std::string& provider,
                                                   sherpaonnx::SttInitializeResult* out) {
  std::vector<OfflineRecognizerConfig> seen;
  sherpaonnx::SttOfflineConfigCaptureForTesting() = [&](const OfflineRecognizerConfig& c) {
    seen.push_back(c);
  };
  sherpaonnx::SttWrapper stt;
  *out = stt.initializeCustom(type, paths, false, std::nullopt, std::nullopt, std::nullopt, provider);
  sherpaonnx::SttOfflineConfigCaptureForTesting() = nullptr;
  return seen;
}

const QnnConfig* FamilyQnn(const OfflineRecognizerConfig& c, sherpaonnx::SttModelKind kind) {
  using K = sherpaonnx::SttModelKind;
  const auto& m = c.model_config;
  switch (kind) {
    case K::kSenseVoice: return &m.sense_voice.qnn_config;
    case K::kZipformerCtc: return &m.zipformer_ctc.qnn_config;
    case K::kNemoCtc: return &m.nemo_ctc.qnn_config;
    case K::kParaformer: return &m.paraformer.qnn_config;
    case K::kTransducer:
    case K::kNemoTransducer: return &m.transducer.qnn_config;
    case K::kWhisper: return &m.whisper.qnn_config;
    case K::kMoonshine: return &m.moonshine.qnn_config;
    default: return nullptr;
  }
}

/** Every family qnn_config other than `kind`'s is empty, and so is every ONNX model slot. */
void ExpectOnlyTheFamilyQnnConfig(const OfflineRecognizerConfig& c, sherpaonnx::SttModelKind kind) {
  using K = sherpaonnx::SttModelKind;
  for (K other : {K::kSenseVoice, K::kZipformerCtc, K::kNemoCtc, K::kParaformer, K::kTransducer,
                  K::kWhisper, K::kMoonshine}) {
    const bool same = other == kind || (other == K::kTransducer && kind == K::kNemoTransducer);
    if (!same) EXPECT_TRUE(FamilyQnn(c, other)->context_binary.empty()) << static_cast<int>(other);
  }
  const auto& m = c.model_config;
  EXPECT_TRUE(m.transducer.encoder.empty() && m.transducer.decoder.empty() && m.transducer.joiner.empty());
  EXPECT_TRUE(m.paraformer.model.empty() && m.nemo_ctc.model.empty() && m.zipformer_ctc.model.empty());
  EXPECT_TRUE(m.sense_voice.model.empty() && m.whisper.encoder.empty() && m.whisper.decoder.empty());
  EXPECT_TRUE(m.moonshine.encoder.empty() && m.moonshine.decoder.empty() &&
              m.moonshine.preprocessor.empty());
}

sherpa_onnx::HostFacts Snapdragon() {
  sherpa_onnx::HostFacts f;
  f.platform = sherpa_onnx::HostPlatform::kAndroid;
  f.android_api = 34;
  f.soc_manufacturer = "QTI";
  f.soc_model = "SM8650";
  return f;
}

}  // namespace

TEST(SttQnnEngine, EveryFamilyGetsItsQnnConfigInSherpaOrder) {
  using K = sherpaonnx::SttModelKind;
  const std::pair<const char*, K> kinds[] = {
      {"sense_voice", K::kSenseVoice}, {"zipformer_ctc", K::kZipformerCtc}, {"nemo_ctc", K::kNemoCtc},
      {"paraformer", K::kParaformer},  {"transducer", K::kTransducer},
      {"nemo_transducer", K::kNemoTransducer}, {"whisper", K::kWhisper}, {"moonshine", K::kMoonshine},
  };
  for (const auto& [type, kind] : kinds) {
    QnnHost h;
    sherpa_onnx::SetHostFactsForTesting(Snapdragon());
    const auto paths = QnnSet(h, kind);
    sherpaonnx::SttInitializeResult r;
    const auto seen = CaptureCustom(type, paths, "qnn", &r);
    EXPECT_FALSE(r.success) << type;  // the host sherpa-onnx has no QNN
    ASSERT_EQ(seen.size(), 1u) << type << ": " << r.error << " " << r.providerReport;
    const OfflineRecognizerConfig& c = seen[0];
    EXPECT_EQ(c.model_config.provider, "qnn") << type;
    const QnnConfig* q = FamilyQnn(c, kind);
    EXPECT_EQ(q->backend_lib, QNN_STUB_LIB) << type;
    EXPECT_EQ(q->system_lib, QNN_STUB_LIB) << type;
    std::string expected;
    for (const auto& b : sherpaonnx::SttQnnContextBinaries(sherpaonnx::SttQnnRoles(kind), paths.qnn)) {
      expected += (expected.empty() ? "" : ",") + b;
    }
    EXPECT_EQ(q->context_binary, expected) << type;
    EXPECT_FALSE(q->htp_perf_mode) << type;
    EXPECT_EQ(c.model_config.model_type, kind == K::kNemoTransducer ? "nemo_transducer" : "") << type;
    EXPECT_EQ(c.model_config.tokens, paths.tokens) << type;
    ExpectOnlyTheFamilyQnnConfig(c, kind);
    // The throw of sherpa-onnx's fatal ends the attempt as create_failed; the process lives on.
    EXPECT_NE(r.providerReport.find("\"reason\":\"create_failed\""), std::string::npos)
        << type << ": " << r.providerReport;
    EXPECT_NE(r.providerReport.find("prepareQnnRuntime was not called"), std::string::npos)
        << r.providerReport;
  }
}

TEST(SttQnnEngine, HtpPerfModeComesFromTheProviderFilePerAttempt) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const std::string file = h.File("qnn.cfg", "htp_perf_mode=1\n");
  const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice);
  sherpaonnx::SttInitializeResult r;
  const auto seen = CaptureCustom("sense_voice", paths, "qnn:" + file + "\nqnn", &r);
  ASSERT_EQ(seen.size(), 2u) << r.providerReport;
  EXPECT_EQ(seen[0].model_config.provider, "qnn");  // the engine takes exactly `qnn`
  EXPECT_TRUE(seen[0].model_config.sense_voice.qnn_config.htp_perf_mode);
  EXPECT_FALSE(seen[1].model_config.sense_voice.qnn_config.htp_perf_mode);  // reset per attempt
}

TEST(SttQnnEngine, AutoDetectAndCustomInitBuildTheSameConfig) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kTransducer);
  sherpaonnx::SttInitializeResult custom;
  const auto c1 = CaptureCustom("transducer", paths, "qnn", &custom);

  sherpaonnx::SttDetectResult detect;
  detect.ok = true;
  detect.selectedKind = sherpaonnx::SttModelKind::kTransducer;
  detect.paths = paths;
  detect.detectedModels.push_back({"transducer", h.dir.string()});
  std::vector<OfflineRecognizerConfig> c2;
  sherpaonnx::SttOfflineConfigCaptureForTesting() = [&](const OfflineRecognizerConfig& c) { c2.push_back(c); };
  sherpaonnx::g_sttDetectStubResult = &detect;
  sherpaonnx::SttWrapper stt;
  const auto autoResult = stt.initialize(h.dir.string(), "", std::nullopt, false, std::nullopt,
                                         std::nullopt, std::nullopt, std::string("qnn"));
  sherpaonnx::g_sttDetectStubResult = nullptr;
  sherpaonnx::SttOfflineConfigCaptureForTesting() = nullptr;
  ASSERT_EQ(c1.size(), 1u);
  ASSERT_EQ(c2.size(), 1u) << autoResult.error;
  const auto& a = c1[0].model_config.transducer.qnn_config;
  const auto& b = c2[0].model_config.transducer.qnn_config;
  EXPECT_EQ(a.context_binary, b.context_binary);
  EXPECT_EQ(a.backend_lib, b.backend_lib);
  EXPECT_EQ(a.system_lib, b.system_lib);
  EXPECT_EQ(a.htp_perf_mode, b.htp_perf_mode);
  EXPECT_EQ(c1[0].model_config.tokens, c2[0].model_config.tokens);
}
