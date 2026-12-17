// QNN engine wiring of the offline recognizer (Q6): the config each attempt hands to
// OfflineRecognizer::Create for a QNN role group, through the custom and the auto-detect init.
// The host sherpa-onnx has no QNN implementation: a qnn attempt that passes the pre-check reaches
// sherpa-onnx's "rebuild with QNN" fatal, which throws (SHERPA_ONNX_THROW_ON_FATAL) and ends as
// failed / create_failed with the process alive.
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "stt_test_init.h"
#include "sherpa-onnx-stt-config-capture.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-model-detect.h"
#include "ort/CoreMlConfig.h"
#include "ort/QnnRuntime.h"
#include "../ort/qnn_runtime_test_utils.h"
#include "sherpa-onnx-qnn-binary-info.h"

#include <cstdint>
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
  /** A stand-in context binary: the stub libQnnSystem reports its first 4 bytes as the SoC id. */
  std::string Binary(const std::string& name, uint32_t soc_id = 57) {
    std::ofstream out(dir / name, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&soc_id), 4);
    out << std::string(64, 'x');
    return (dir / name).string();
  }
};

/** The QNN set of `kind`, every role a real file. */
sherpaonnx::SttModelPaths QnnSet(QnnHost& h, sherpaonnx::SttModelKind kind) {
  sherpaonnx::SttModelPaths p;
  for (auto role : sherpaonnx::SttQnnRoles(kind)) {
    sherpaonnx::SttQnnRolePath(p.qnn, role) = h.Binary(sherpaonnx::SttQnnRoleFileName(role));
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
  *out = stt_test::InitCustom(stt, type, paths, false, std::nullopt, std::nullopt, std::nullopt, provider);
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

TEST(SttQnnEngine, PreparedLibrariesReachBinaryInspectionPrecheckAndRecognizer) {
  QnnHost h;
  sherpa_onnx_test::ScopedQnnRuntime runtime;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const auto prepared = sherpa_onnx::PrepareQnnRuntime(runtime.Install(h.dir));
  ASSERT_TRUE(prepared.ok) << prepared.message;
  sherpaonnx::SttInitializeResult result;
  const auto seen = CaptureCustom("sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice), "qnn", &result);
  ASSERT_EQ(seen.size(), 1u) << result.providerReport;
  const auto& q = seen.front().model_config.sense_voice.qnn_config;
  EXPECT_EQ(q.backend_lib, (fs::canonical(h.dir) / "libQnnHtp.so").string());
  EXPECT_EQ(q.system_lib, (fs::canonical(h.dir) / "libQnnSystem.so").string());
}

TEST(SttQnnEngine, ConcurrentPrepareDuringBinaryInfoReadReportsSelectionChangeAndRetries) {
  QnnHost h;
  sherpa_onnx_test::ScopedQnnRuntime runtime;
  const auto binary = h.Binary("model.bin");
  runtime.PrepareBeforeNextPin(runtime.Install(h.dir));
  const auto stale = sherpaonnx::model_detect::ReadQnnBinaryInfo(binary);
  ASSERT_TRUE(runtime.prepared.ok) << runtime.prepared.message;
  EXPECT_EQ(stale.status, "library_missing");
  EXPECT_EQ(stale.detail.find("qnn_selection_changed:"), 0u);
  const auto retry = sherpaonnx::model_detect::ReadQnnBinaryInfo(binary);
  EXPECT_EQ(retry.status, "ok") << retry.detail;
  EXPECT_EQ(retry.socModelId, 57u);
}

TEST(SttQnnEngine, ConcurrentPrepareDuringCreateRefusesStaleAttemptAndRetriesWithBothPaths) {
  QnnHost h;
  sherpa_onnx_test::ScopedQnnRuntime runtime;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice);
  const auto options = runtime.Install(h.dir);
  runtime.PrepareBeforeNextPin(options);
  sherpaonnx::SttInitializeResult result;
  EXPECT_TRUE(CaptureCustom("sense_voice", paths, "qnn", &result).empty());
  ASSERT_TRUE(runtime.prepared.ok) << runtime.prepared.message;
  EXPECT_NE(result.providerReport.find("runtime_missing"), std::string::npos) << result.providerReport;
  EXPECT_NE(result.providerReport.find("qnn_selection_changed:"), std::string::npos) << result.providerReport;
  const auto seen = CaptureCustom("sense_voice", paths, "qnn", &result);
  ASSERT_EQ(seen.size(), 1u) << result.providerReport;
  const auto& q = seen.front().model_config.sense_voice.qnn_config;
  EXPECT_EQ(q.backend_lib, options.lib_dir + "/libQnnHtp.so");
  EXPECT_EQ(q.system_lib, options.lib_dir + "/libQnnSystem.so");
}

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
    EXPECT_NE(r.providerReport.find("prepareQnnRuntime has not succeeded in this process"), std::string::npos)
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
  const auto autoResult = stt_test::InitAuto(stt, h.dir.string(), "", std::nullopt, false, std::nullopt,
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

// ---- The pre-check on the model files (Q6.5): one outcome per case, nothing built ---------------

namespace {
sherpaonnx::SttInitializeResult InitWith(QnnHost& h, const std::string& type,
                                         const sherpaonnx::SttModelPaths& paths,
                                         const std::string& provider, size_t* built) {
  sherpaonnx::SttInitializeResult r;
  *built = CaptureCustom(type, paths, provider, &r).size();
  (void)h;
  return r;
}
}  // namespace

TEST(SttQnnEngine, CpuOnAQnnPackIsModelMismatchAndInitFailed) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  size_t built = 0;
  const auto r = InitWith(h, "sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice), "cpu", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("\"kind\":\"init_failed\""), std::string::npos) << r.providerReport;
  EXPECT_NE(r.providerReport.find("\"reason\":\"model_mismatch\""), std::string::npos) << r.providerReport;
}

TEST(SttQnnEngine, QnnOnAnOnnxModelIsModelMismatch) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  sherpaonnx::SttModelPaths onnx;
  onnx.ctcModel = h.File("model.onnx");
  onnx.tokens = h.File("tokens.txt");
  size_t built = 0;
  const auto r = InitWith(h, "sense_voice", onnx, "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("\"kind\":\"provider_failed\""), std::string::npos) << r.providerReport;
  EXPECT_NE(r.providerReport.find("\"reason\":\"model_mismatch\""), std::string::npos) << r.providerReport;
}

TEST(SttQnnEngine, AnotherSocsPackIsModelMismatchBeforeAnythingIsLoaded) {
  QnnHost h;
  auto other = Snapdragon();
  other.soc_model = "SM8750";
  sherpa_onnx::SetHostFactsForTesting(other);
  size_t built = 0;
  const auto r = InitWith(h, "sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice), "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("model_mismatch"), std::string::npos) << r.providerReport;
  EXPECT_NE(r.providerReport.find("for SM8650; this device is SM8750"), std::string::npos) << r.providerReport;
}

TEST(SttQnnEngine, ANonQualcommDeviceIsModelMismatchWithoutAnyLibrary) {
  QnnHost h;
  sherpa_onnx::SetQnnLibrariesForTesting("/nonexistent/libQnnHtp.so", "/nonexistent/libQnnSystem.so");
  auto unisoc = Snapdragon();
  unisoc.soc_manufacturer = "Spreadtrum";
  unisoc.soc_model = "SC9863A";
  sherpa_onnx::SetHostFactsForTesting(unisoc);
  size_t built = 0;
  const auto r = InitWith(h, "sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice), "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("model_mismatch"), std::string::npos) << r.providerReport;
  EXPECT_NE(r.providerReport.find("not a Qualcomm SoC"), std::string::npos) << r.providerReport;
}

TEST(SttQnnEngine, MissingRuntimeOnAnEligibleDeviceIsRuntimeMissing) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice);
  size_t built = 0;
  // No libQnnSystem.so: the pack's SoC cannot be read.
  sherpa_onnx::SetQnnLibrariesForTesting(QNN_STUB_LIB, "/nonexistent/libQnnSystem.so");
  auto r = InitWith(h, "sense_voice", paths, "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("\"reason\":\"runtime_missing\""), std::string::npos) << r.providerReport;
  // libQnnSystem.so there, no libQnnHtp.so.
  sherpa_onnx::SetQnnLibrariesForTesting("/nonexistent/libQnnHtp.so", QNN_STUB_LIB);
  r = InitWith(h, "sense_voice", paths, "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("\"reason\":\"runtime_missing\""), std::string::npos) << r.providerReport;
  EXPECT_NE(r.providerReport.find("libQnnHtp.so"), std::string::npos) << r.providerReport;
}

TEST(SttQnnEngine, ABadHtpPerfModeIsOptionsRejected) {
  QnnHost h;
  sherpa_onnx::SetHostFactsForTesting(Snapdragon());
  const std::string bad = h.File("bad.cfg", "htp_perf_mode=fast\n");
  const std::string ort = h.File("ort.cfg", "htp_performance_mode=burst\n");
  size_t built = 0;
  for (const std::string& file : {bad, ort}) {
    const auto r = InitWith(h, "sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice),
                            "qnn:" + file, &built);
    EXPECT_EQ(built, 0u);
    EXPECT_NE(r.providerReport.find("\"reason\":\"options_rejected\""), std::string::npos) << r.providerReport;
  }
}

TEST(SttQnnEngine, IosAnswersPlatformForQnnAndModelMismatchForCpu) {
  QnnHost h;
  sherpa_onnx::HostFacts ios;
  ios.platform = sherpa_onnx::HostPlatform::kIos;
  ios.os_major = 17;
  sherpa_onnx::SetHostFactsForTesting(ios);
  const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice);
  size_t built = 0;
  auto r = InitWith(h, "sense_voice", paths, "qnn", &built);
  EXPECT_NE(r.providerReport.find("\"reason\":\"platform\""), std::string::npos) << r.providerReport;
  r = InitWith(h, "sense_voice", paths, "cpu", &built);
  EXPECT_NE(r.providerReport.find("\"reason\":\"model_mismatch\""), std::string::npos) << r.providerReport;
  EXPECT_EQ(built, 0u);
}

TEST(SttQnnEngine, AStreamingQnnPackIsRefusedByTheOfflineRecognizerBeforeCreate) {
  for (const char* type : {"transducer", "nemo_transducer"}) {
    QnnHost h;
    sherpa_onnx::SetHostFactsForTesting(Snapdragon());
    const auto paths = QnnSet(h, sherpaonnx::SttModelKind::kTransducer);
    h.File("info.txt", "chunk_size=160ms\n");
    size_t built = 0;
    sherpaonnx::SttInitializeResult r;
    built = CaptureCustom(type, paths, "qnn", &r).size();
    EXPECT_EQ(built, 0u) << type;
    EXPECT_EQ(r.errorCode, "STT_INVALID_ARGUMENT") << r.error;
    EXPECT_EQ(r.error.find("model is streaming-only; createStt needs an offline model"), 0u) << type << ": " << r.error;
    EXPECT_TRUE(r.providerReport.empty()) << r.providerReport;
  }
}

TEST(SttQnnEngine, AWrongSocPackIsModelMismatchWithoutLoadingTheHtpLibrary) {
  QnnHost h;
  auto other = Snapdragon();
  other.soc_model = "SM8750";
  sherpa_onnx::SetHostFactsForTesting(other);
  // No libQnnHtp.so: the SoC comparison comes first, so the answer is still model_mismatch.
  sherpa_onnx::SetQnnLibrariesForTesting("/nonexistent/libQnnHtp.so", QNN_STUB_LIB);
  size_t built = 0;
  const auto r = InitWith(h, "sense_voice", QnnSet(h, sherpaonnx::SttModelKind::kSenseVoice), "qnn", &built);
  EXPECT_EQ(built, 0u);
  EXPECT_NE(r.providerReport.find("\"reason\":\"model_mismatch\""), std::string::npos) << r.providerReport;
  EXPECT_EQ(r.providerReport.find("libQnnHtp"), std::string::npos) << r.providerReport;
}
