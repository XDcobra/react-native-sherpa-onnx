/**
 * Host-side tests for CTC alignment core + ONNX Runtime (Linux/macOS CI).
 * Fixtures under test/fixtures/alignment/ (or TEST_FIXTURES_DIR).
 *
 * - OrtSmoke / WavFixture / CtcAlignmentCore (tiny stub) / VocabProfile: no real pack.
 * - CtcAlignmentGolden: real wav2vec2-base-960h-int8 E2E on 0-en.wav (ALIGNMENT_MODEL_DIR).
 *   No ALIGNMENT_MODEL_DIR and no unpacked pack under build/ or dist/ → SKIPPED with an
 *   unpack hint. An ALIGNMENT_MODEL_DIR that is set but has no model.onnx → hard FAIL, so
 *   a CI job that provides the pack cannot silently skip. Audio-host CI filters this suite
 *   out; test-alignment-host.yml downloads the pack and runs the full binary.
 */

#include <gtest/gtest.h>

#include "common/SoError.h"

#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <new>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

#include "onnxruntime/core/session/onnxruntime_c_api.h"
#include "alignment-engine.h"
#include "alignment-options.h"
#include "init/SoEngineRegistry.h"
#include "sherpa_onnx_alignment_engine.hpp"
#include "sherpa_onnx_ctc_alignment.hpp"
#include "ort/ApplyOrtProvider.h"
#include "ort/OomInjection.h"
#include "ort/ProviderLadder.h"

TEST(AlignmentOptions, SampleCountsClampBeforeConversion) {
  using sherpaonnx::alignment::SanitizeSampleCount;
  EXPECT_EQ(SanitizeSampleCount(-2.0), 0);
  EXPECT_EQ(SanitizeSampleCount(5.9), 5);
  EXPECT_EQ(SanitizeSampleCount(3e9), std::numeric_limits<int32_t>::max());
  EXPECT_EQ(SanitizeSampleCount(std::numeric_limits<double>::infinity()), 0);
  EXPECT_EQ(SanitizeSampleCount(std::numeric_limits<double>::quiet_NaN()), 0);
}

TEST(AlignmentOptions, PcmBoundsAreCheckedBeforeConversion) {
  using sherpaonnx::alignment::ValidatePcmSlice;
  constexpr auto max = std::numeric_limits<int32_t>::max();
  EXPECT_EQ(ValidatePcmSlice("off_audio", max - 1.0, 1.0), max);
  EXPECT_THROW(ValidatePcmSlice("off_audio", max, 1), SoCodedError);
  EXPECT_THROW(ValidatePcmSlice("off_audio", 0, 3e9), SoCodedError);
  EXPECT_THROW(ValidatePcmSlice("off_audio", 1.25, 2), SoCodedError);
  EXPECT_THROW(ValidatePcmSlice("off_audio", 0, 0), SoCodedError);
  EXPECT_THROW(ValidatePcmSlice("off_audio", -1, 2), SoCodedError);
  EXPECT_THROW(ValidatePcmSlice("off_audio", std::numeric_limits<double>::quiet_NaN(), 2), SoCodedError);
}

TEST(AlignmentOptions, ModeAndGranularityNormalizeTheSameKeywords) {
  using sherpaonnx::alignment::NormalizeAlignmentGranularity;
  using sherpaonnx::alignment::NormalizeAlignmentMode;
  EXPECT_EQ(NormalizeAlignmentMode("  EstiMated\t"), "estimated");
  EXPECT_EQ(NormalizeAlignmentMode("VaD"), "vad");
  EXPECT_EQ(NormalizeAlignmentGranularity("  "), "sentence");
  EXPECT_EQ(NormalizeAlignmentGranularity("CHAracter"), "character");
  EXPECT_THROW(NormalizeAlignmentMode("automatic"), std::invalid_argument);
  EXPECT_THROW(NormalizeAlignmentGranularity("line"), std::invalid_argument);
}

namespace {

std::string RepoRelativeFixture(const char* relative_from_test_fixtures) {
  const char* env = std::getenv("TEST_FIXTURES_DIR");
  if (env && env[0] != '\0') {
    std::string base = env;
    if (base.back() != '/') {
      base += '/';
    }
    return base + relative_from_test_fixtures;
  }
  return std::string("test/fixtures/") + relative_from_test_fixtures;
}

std::string ReadWholeFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error("cannot open: " + path);
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

/** Minimal 16-bit mono PCM WAV reader; returns float samples -1..1 and sample rate. */
bool ReadWavPcmMonoFloat(const std::string& path, std::vector<float>* out_samples, int32_t* out_rate) {
  out_samples->clear();
  *out_rate = 0;
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp) {
    return false;
  }
  char riff[4];
  if (std::fread(riff, 1, 4, fp) != 4 || std::memcmp(riff, "RIFF", 4) != 0) {
    std::fclose(fp);
    return false;
  }
  uint32_t riff_sz = 0;
  if (std::fread(&riff_sz, 4, 1, fp) != 1) {
    std::fclose(fp);
    return false;
  }
  char wave[4];
  if (std::fread(wave, 1, 4, fp) != 4 || std::memcmp(wave, "WAVE", 4) != 0) {
    std::fclose(fp);
    return false;
  }

  int32_t sample_rate = 0;
  uint16_t num_channels = 0;
  uint16_t bits = 0;
  int64_t data_bytes = -1;

  while (!std::feof(fp)) {
    char id[4];
    if (std::fread(id, 1, 4, fp) != 4) {
      break;
    }
    uint32_t chunk_size = 0;
    if (std::fread(&chunk_size, 4, 1, fp) != 1) {
      break;
    }
    long chunk_start = std::ftell(fp);

    if (std::memcmp(id, "fmt ", 4) == 0) {
      uint16_t audio_format = 0;
      if (chunk_size < 16 || std::fread(&audio_format, 2, 1, fp) != 1) {
        std::fseek(fp, chunk_start + static_cast<long>(chunk_size), SEEK_SET);
        continue;
      }
      if (std::fread(&num_channels, 2, 1, fp) != 1) {
        std::fclose(fp);
        return false;
      }
      uint32_t sr = 0;
      if (std::fread(&sr, 4, 1, fp) != 1) {
        std::fclose(fp);
        return false;
      }
      std::fseek(fp, 4, SEEK_CUR);
      std::fseek(fp, 2, SEEK_CUR);
      if (std::fread(&bits, 2, 1, fp) != 1) {
        std::fclose(fp);
        return false;
      }
      sample_rate = static_cast<int32_t>(sr);
      if (audio_format != 1 || num_channels != 1 || bits != 16) {
        std::fclose(fp);
        return false;
      }
    } else if (std::memcmp(id, "data", 4) == 0) {
      data_bytes = static_cast<int64_t>(chunk_size);
      const size_t n = static_cast<size_t>(chunk_size / 2);
      out_samples->resize(n);
      for (size_t i = 0; i < n; ++i) {
        int16_t s = 0;
        if (std::fread(&s, 2, 1, fp) != 1) {
          std::fclose(fp);
          return false;
        }
        (*out_samples)[i] = static_cast<float>(s) / 32768.0f;
      }
      break;
    }
    std::fseek(fp, chunk_start + static_cast<long>(chunk_size) + static_cast<long>(chunk_size & 1u), SEEK_SET);
  }
  std::fclose(fp);
  if (sample_rate <= 0 || data_bytes < 0 || out_samples->empty()) {
    return false;
  }
  *out_rate = sample_rate;
  return true;
}

static const OrtApi* OrtApiOrNull() {
  const OrtApiBase* base = OrtGetApiBase();
  if (!base) {
    return nullptr;
  }
  constexpr uint32_t kMin = 17;
  for (uint32_t ver = ORT_API_VERSION; ver >= kMin; --ver) {
    const OrtApi* api = base->GetApi(ver);
    if (api && api->CreateEnv && api->CreateSession) {
      return api;
    }
  }
  return nullptr;
}

void OrtCheck(const OrtApi* api, OrtStatus* st, const char* what) {
  if (!st) {
    return;
  }
  std::string msg = what;
  msg += ": ";
  msg += api->GetErrorMessage(st);
  api->ReleaseStatus(st);
  throw std::runtime_error(msg);
}

/** ORT integration smoke: session + Run() on relu_smoke.onnx (see file header). */
TEST(OrtSmoke, ReluSmokeRuns) {
  const std::string model = RepoRelativeFixture("alignment/relu_smoke.onnx");
  FILE* check = std::fopen(model.c_str(), "rb");
  ASSERT_TRUE(check != nullptr) << "missing fixture: " << model;
  std::fclose(check);

  const OrtApi* api = OrtApiOrNull();
  ASSERT_TRUE(api != nullptr);

  OrtEnv* env = nullptr;
  OrtSessionOptions* so = nullptr;
  OrtSession* sess = nullptr;
  OrtAllocator* alloc = nullptr;
  OrtMemoryInfo* mem = nullptr;
  OrtValue* inX = nullptr;
  OrtValue* outY = nullptr;
  char* name_in = nullptr;
  char* name_out = nullptr;

  OrtCheck(api, api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "ctc-test", &env), "CreateEnv");
  OrtCheck(api, api->CreateSessionOptions(&so), "CreateSessionOptions");
  OrtCheck(api, api->CreateSession(env, model.c_str(), so, &sess), "CreateSession");
  OrtCheck(api, api->GetAllocatorWithDefaultOptions(&alloc), "GetAllocator");

  size_t in_count = 0;
  size_t out_count = 0;
  OrtCheck(api, api->SessionGetInputCount(sess, &in_count), "SessionGetInputCount");
  OrtCheck(api, api->SessionGetOutputCount(sess, &out_count), "SessionGetOutputCount");
  ASSERT_EQ(in_count, 1u);
  ASSERT_EQ(out_count, 1u);

  OrtCheck(api, api->SessionGetInputName(sess, 0, alloc, &name_in), "SessionGetInputName");
  OrtCheck(api, api->SessionGetOutputName(sess, 0, alloc, &name_out), "SessionGetOutputName");

  OrtCheck(api, api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem), "CreateCpuMemoryInfo");

  float buf[2] = {-1.0f, 2.0f};
  int64_t shape[2] = {1, 2};
  OrtCheck(
      api,
      api->CreateTensorWithDataAsOrtValue(mem, buf, sizeof(buf), shape, 2, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inX),
      "CreateTensor in");

  const char* in_names[] = {name_in};
  const char* out_names[] = {name_out};
  const OrtValue* in_vals[] = {inX};
  OrtCheck(api, api->Run(sess, nullptr, in_names, in_vals, 1, out_names, 1, &outY), "Run");

  float* out_data = nullptr;
  OrtCheck(api, api->GetTensorMutableData(outY, reinterpret_cast<void**>(&out_data)), "GetTensorMutableData");
  ASSERT_NE(out_data, nullptr);
  EXPECT_NEAR(out_data[0], 0.0f, 1e-5f);
  EXPECT_NEAR(out_data[1], 2.0f, 1e-5f);

  if (name_in) {
    (void)api->AllocatorFree(alloc, name_in);
  }
  if (name_out) {
    (void)api->AllocatorFree(alloc, name_out);
  }
  if (outY) {
    api->ReleaseValue(outY);
  }
  if (inX) {
    api->ReleaseValue(inX);
  }
  if (mem) {
    api->ReleaseMemoryInfo(mem);
  }
  if (sess) {
    api->ReleaseSession(sess);
  }
  if (so) {
    api->ReleaseSessionOptions(so);
  }
  if (env) {
    api->ReleaseEnv(env);
  }
}

/** Fixture I/O: real WAV loads; RMS check avoids silent/broken files (see file header). */
TEST(WavFixture, ZeroEnWavLoadsAsPcmMono16) {
  const std::string path = RepoRelativeFixture("alignment/0-en.wav");
  std::vector<float> samples;
  int32_t rate = 0;
  ASSERT_TRUE(ReadWavPcmMonoFloat(path, &samples, &rate)) << path;
  EXPECT_GT(rate, 0);
  EXPECT_GT(samples.size(), 1000u);
  float energy = 0.f;
  for (float s : samples) {
    energy += s * s;
  }
  energy = std::sqrt(energy / static_cast<float>(samples.size()));
  EXPECT_GT(energy, 1e-6f);
}

/** End-to-end smoke for CtcAlignmentSession::Align with stub model (see file header). */
TEST(CtcAlignmentCore, PipelineWithTinyLinearModel) {
  const std::string model = RepoRelativeFixture("alignment/tiny_ctc_linear.onnx");
  const std::string vocab_path = RepoRelativeFixture("alignment/tiny_vocab.json");
  FILE* m = std::fopen(model.c_str(), "rb");
  ASSERT_TRUE(m != nullptr) << "missing " << model;
  std::fclose(m);

  const std::string vocab_json = ReadWholeFile(vocab_path);
  std::vector<float> samples(100, 0.02f);
  auto session = sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(model, vocab_json);
  auto result = session->Align("A", samples.data(), samples.size(), 16000);

  ASSERT_FALSE(result.chars.empty());
  ASSERT_FALSE(result.words.empty());
  // Exercise the model path through the shared resampler at a foreign input rate.
  std::vector<float> foreignSamples(276, 0.02f);
  const auto foreign = session->Align("A", foreignSamples.data(), foreignSamples.size(), 44100);
  ASSERT_FALSE(foreign.words.empty());
  EXPECT_GT(result.blank_ratio, 0.0);
  EXPECT_LT(result.blank_ratio, 1.0);
  const auto forced = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
      *session, "A", samples.data(), samples.size(), 16000, "word", "");
  EXPECT_DOUBLE_EQ(forced.diagnostics.ctc_blank_ratio, result.blank_ratio);
  for (const auto& w : result.words) {
    EXPECT_GE(w.start_s, 0.0);
    EXPECT_GE(w.end_s, w.start_s);
  }
  for (const auto& c : result.chars) {
    EXPECT_GE(c.start_s, 0.0);
    EXPECT_GE(c.end_s, c.start_s);
  }
}

// ---- the attempt list of the alignment session ------------------------------------

namespace {
struct TinyAlignmentInput {
  std::string model = RepoRelativeFixture("alignment/tiny_ctc_linear.onnx");
  std::string vocab = ReadWholeFile(RepoRelativeFixture("alignment/tiny_vocab.json"));
  std::vector<float> samples = std::vector<float>(100, 0.02f);
};

size_t CountOf(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}
}  // namespace

TEST(CtcAlignmentProvider, AListFallsToTheNextEntryAndReportsEveryAttempt) {
  TinyAlignmentInput in;
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  const auto session = sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(
      in.model, in.vocab, "no-such-provider\ncpu", 0, &info);
  const auto result = session->Align("A", in.samples.data(), in.samples.size(), 16000);
  EXPECT_FALSE(result.words.empty());
  EXPECT_EQ(info.execution_provider, "cpu");
  EXPECT_EQ(session->ExecutionProvider(), "cpu");
  EXPECT_EQ(session->ProviderReport(), info.report);
  const std::string report = info.report;
  EXPECT_NE(report.find("\"kind\":\"ok\""), std::string::npos) << report;
  EXPECT_NE(report.find("\"reason\":\"unknown_provider\""), std::string::npos) << report;
  EXPECT_EQ(CountOf(report, "\"outcome\""), 2u) << report;
}

TEST(CtcAlignmentProvider, AStringThatCannotCreateTheSessionIsAProviderFailureNotCpu) {
  TinyAlignmentInput in;
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(in.model, in.vocab,
                                                            "no-such-provider", 0, &info);
    FAIL() << "the unknown provider must not become cpu";
  } catch (const std::exception& e) {
    EXPECT_EQ(std::string(e.what()).rfind("ALIGNMENT_PROVIDER_FAILED:", 0), 0u) << e.what();
  }
  const std::string report = info.report;
  EXPECT_NE(report.find("\"kind\":\"provider_failed\""), std::string::npos) << report;
  EXPECT_EQ(CountOf(report, "\"outcome\""), 1u) << report;
}

TEST(CtcAlignmentProvider, OutOfMemoryEndsTheListAsATypedBadAlloc) {
  TinyAlignmentInput in;
  sherpaonnx::SetOomInjectionOverride("alignment:init");
  bool threw = false;
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(in.model, in.vocab, "cpu\ncpu", 0,
                                                            &info);
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  sherpaonnx::SetOomInjectionOverride(nullptr);
  EXPECT_TRUE(threw);
  const std::string report = info.report;
  EXPECT_NE(report.find("\"kind\":\"out_of_memory\""), std::string::npos) << report;
  EXPECT_EQ(CountOf(report, "\"outcome\""), 1u) << report;
}

// The alignment session is one of the SDK's own sessions: nnapi is tried whatever the
// sherpa-onnx build, and the whole `<name>:<file>` entry reaches its session options.
TEST(CtcAlignmentProvider, OwnSessionGetsNnapiAndTheKeysOfItsFile) {
  TinyAlignmentInput in;
  const std::string file =
      (std::filesystem::temp_directory_path() / "sherpa-onnx-alignment-nnapi.config").string();
  std::ofstream(file) << "NNAPI_FLAG_USE_FP16=1\n";
  std::vector<sherpa_onnx::OrtProviderAttempt> applied;
  sherpa_onnx::HostFacts android;
  android.platform = sherpa_onnx::HostPlatform::kAndroid;
  android.android_api = 33;
  sherpa_onnx::SetHostFactsForTesting(android);
  sherpa_onnx::SetOrtAvailableProvidersForTesting({"NnapiExecutionProvider", "CPUExecutionProvider"});
  sherpa_onnx::SetOrtProviderApplyObserverForTesting(
      [&](const sherpa_onnx::OrtProviderAttempt& a) { applied.push_back(a); });
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(in.model, in.vocab, "nnapi:" + file,
                                                            0, &info);
  } catch (const std::exception&) {
    // The host has no NNAPI: the attempt is built and fails there.
  }
  const std::string report = info.report;
  sherpa_onnx::SetOrtProviderApplyObserverForTesting({});
  sherpa_onnx::ClearHostFactsForTesting();
  sherpa_onnx::ClearOrtAvailableProvidersForTesting();
  std::remove(file.c_str());
  EXPECT_EQ(report.find("not_compiled"), std::string::npos) << report;
  EXPECT_NE(report.find("\"reason\":\"create_failed\""), std::string::npos) << report;
  ASSERT_EQ(applied.size(), 1u);
  EXPECT_EQ(applied[0].provider, "nnapi");
  EXPECT_EQ(applied[0].ep_options.at("NNAPI_FLAG_USE_FP16"), "1");
}

TEST(CtcAlignmentProvider, CoreMlKeysOfTheFileReachTheSession) {
  TinyAlignmentInput in;
  const std::string file =
      (std::filesystem::temp_directory_path() / "sherpa-onnx-alignment-coreml.config").string();
  std::ofstream(file) << "ModelFormat=MLProgram\nMLComputeUnits=CPUOnly\n";
  std::vector<sherpa_onnx::OrtProviderAttempt> applied;
  sherpa_onnx::SetOrtProviderApplyObserverForTesting(
      [&](const sherpa_onnx::OrtProviderAttempt& a) { applied.push_back(a); });
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    sherpa_onnx::ctc_alignment::CtcAlignmentSession::Create(in.model, in.vocab, "coreml:" + file,
                                                            0, &info);
  } catch (const std::exception&) {
  }
  const std::string report = info.report;
  sherpa_onnx::SetOrtProviderApplyObserverForTesting({});
  std::remove(file.c_str());
  ASSERT_EQ(applied.size(), 1u) << report;
  EXPECT_EQ(applied[0].provider, "coreml");
  EXPECT_EQ(applied[0].Describe(), "CoreML (ModelFormat=MLProgram)");
  EXPECT_EQ(applied[0].ep_options.at("MLComputeUnits"), "CPUOnly");
}

// The provider belongs to the session, not to the thread: one info object per create, a failed
// create fills it as far as it got, and nothing leaks into the next create.
TEST(CtcAlignmentProvider, TheInfoBelongsToTheCreateAndNothingLeaksIntoTheNext) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  sherpa_onnx::ctc_alignment::ProviderInfo failed;
  EXPECT_THROW(CtcAlignmentSession::Create(in.model, in.vocab, "no-such-provider", 0, &failed),
               std::exception);
  EXPECT_NE(failed.report.find("provider_failed"), std::string::npos) << failed.report;

  // The next create on the same thread starts from a clean info, whatever came before.
  sherpa_onnx::ctc_alignment::ProviderInfo next;
  const auto session = CtcAlignmentSession::Create(in.model, in.vocab, "cpu", 0, &next);
  EXPECT_EQ(next.execution_provider, "cpu");
  EXPECT_NE(next.report.find("\"kind\":\"ok\""), std::string::npos) << next.report;
  EXPECT_EQ(next.report.find("no-such-provider"), std::string::npos) << next.report;

  // A create that fails before it reaches the attempt list reports no attempts, and the object
  // passed in is reset (no stale report from an earlier create).
  sherpa_onnx::ctc_alignment::ProviderInfo reused = next;
  EXPECT_THROW(CtcAlignmentSession::Create("", in.vocab, "cpu", 0, &reused), std::exception);
  EXPECT_TRUE(reused.report.empty()) << reused.report;
  EXPECT_EQ(reused.execution_provider, "cpu");
}

// A session reports the attempts that created it, however many runs it served.
TEST(CtcAlignmentProvider, ASessionReportsItsOriginalAttemptsForEveryRun) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  const auto session = CtcAlignmentSession::Create(in.model, in.vocab, "no-such-provider\ncpu");
  for (int i = 0; i < 2; ++i) {
    session->Align("A", in.samples.data(), in.samples.size(), 16000);
    EXPECT_EQ(session->ExecutionProvider(), "cpu");
    EXPECT_EQ(CountOf(session->ProviderReport(), "\"outcome\""), 2u) << session->ProviderReport();
  }
}

TEST(VocabProfile, MmsPrefersBlankZeroAndNoDelimiter) {
  using namespace sherpa_onnx::ctc_alignment;
  const std::string vocab_json =
      ReadWholeFile(RepoRelativeFixture("alignment/vocab_mms_fa.json"));
  const AlignmentVocabProfile profile = ResolveVocabProfile("", vocab_json);
  EXPECT_EQ(profile.blankId, 0);
  EXPECT_EQ(profile.unkId, 3);
  EXPECT_EQ(profile.wordDelimiterId, -1);
  EXPECT_EQ(profile.caseMode, CaseMode::kLower);

  const BuiltTokens built = BuildTokens("hello world", profile);
  ASSERT_FALSE(built.ids.empty());
  // No word-delimiter emissions when vocab has no '|'.
  for (int32_t wi : built.wordIndex) {
    EXPECT_GE(wi, 0);
  }
  // Two words → word indices 0 then 1.
  EXPECT_EQ(built.wordIndex.front(), 0);
  EXPECT_EQ(built.wordIndex.back(), 1);
  int32_t maxWord = 0;
  for (int32_t wi : built.wordIndex) {
    maxWord = std::max(maxWord, wi);
  }
  EXPECT_EQ(maxWord, 1);
}

TEST(VocabProfile, VoxPopuliKeepsUmlautsAndDelimiter) {
  using namespace sherpa_onnx::ctc_alignment;
  const std::string vocab_json =
      ReadWholeFile(RepoRelativeFixture("alignment/vocab_voxpopuli_de.json"));
  const AlignmentVocabProfile profile = ResolveVocabProfile("", vocab_json);
  EXPECT_EQ(profile.blankId, 0);
  EXPECT_EQ(profile.wordDelimiterId, 4);
  EXPECT_EQ(profile.caseMode, CaseMode::kLower);

  const BuiltTokens built = BuildTokens("für groß", profile);
  ASSERT_GE(built.ids.size(), 5u);
  // Expect a delimiter emission between the two words.
  bool saw_delim = false;
  for (int32_t wi : built.wordIndex) {
    if (wi < 0) {
      saw_delim = true;
      break;
    }
  }
  EXPECT_TRUE(saw_delim);
  // ü and ß must be present as alignable chars (not skipped).
  bool saw_u_umlaut = false;
  bool saw_eszett = false;
  for (const auto& d : built.display) {
    if (d == "ü") {
      saw_u_umlaut = true;
    }
    if (d == "ß") {
      saw_eszett = true;
    }
  }
  EXPECT_TRUE(saw_u_umlaut);
  EXPECT_TRUE(saw_eszett);
}

TEST(VocabProfile, XlsrUsesBracketPadAsBlank) {
  using namespace sherpa_onnx::ctc_alignment;
  const std::string vocab_json =
      ReadWholeFile(RepoRelativeFixture("alignment/vocab_xlsr_pad.json"));
  const AlignmentVocabProfile profile = ResolveVocabProfile("", vocab_json);
  EXPECT_EQ(profile.blankId, 50);
  EXPECT_EQ(profile.unkId, 49);
  EXPECT_EQ(profile.wordDelimiterId, 48);
  // Both cases present → kNone; lookup still finds lowercase letters.
  EXPECT_EQ(profile.caseMode, CaseMode::kNone);

  const BuiltTokens built = BuildTokens("Hi there", profile);
  ASSERT_FALSE(built.ids.empty());
  bool saw_delim = false;
  for (int32_t wi : built.wordIndex) {
    if (wi < 0) {
      saw_delim = true;
    }
  }
  EXPECT_TRUE(saw_delim);
}

// Python's json.dump writes non-ASCII tokens as \uXXXX by default; they must come out as the
// characters (as JSON.parse reads them), not as the letters "u00e9" (which turn into <unk>).
TEST(VocabProfile, UnicodeEscapesInTokensAreDecoded) {
  using namespace sherpa_onnx::ctc_alignment;
  const std::string vocab_json =
      "{\"<pad>\": 0, \"<unk>\": 1, \"|\": 2, \"a\": 3, "
      "\"\\u00e9\": 4, \"\\u00C9\": 5, \"\\u0131\": 6, "          // e-acute, E-acute, dotless i
      "\"\\ud83d\\ude00\": 7, "                                   // surrogate pair: U+1F600
      "\"\\ud83d\": 8, "                                          // lone high surrogate
      "\"q\\u0027\": 9, \"\\/\": 10, \"\\\\\": 11, \"\\\"\": 12}";
  const AlignmentVocabProfile profile = ResolveVocabProfile("", vocab_json);
  const auto id_of = [&](const std::string& token) {
    const auto it = profile.vocab.find(token);
    return it == profile.vocab.end() ? -1 : it->second;
  };
  EXPECT_EQ(id_of("\xC3\xA9"), 4);              // U+00E9
  EXPECT_EQ(id_of("\xC3\x89"), 5);              // U+00C9, upper-case hex digits
  EXPECT_EQ(id_of("\xC4\xB1"), 6);              // U+0131
  EXPECT_EQ(id_of("\xF0\x9F\x98\x80"), 7);      // U+1F600 from the surrogate pair
  EXPECT_EQ(id_of("\xEF\xBF\xBD"), 8);          // a lone surrogate becomes U+FFFD
  EXPECT_EQ(id_of("q'"), 9);
  EXPECT_EQ(id_of("/"), 10);
  EXPECT_EQ(id_of("\\"), 11);
  EXPECT_EQ(id_of("\""), 12);
  EXPECT_EQ(id_of("u00e9"), -1);
}

TEST(VocabProfile, EscapedAndLiteralSpellingsOfATokenAreTheSameKey) {
  using namespace sherpa_onnx::ctc_alignment;
  const AlignmentVocabProfile escaped =
      ResolveVocabProfile("", "{\"<pad>\": 0, \"<unk>\": 1, \"\\u00fc\": 2}");
  const AlignmentVocabProfile literal =
      ResolveVocabProfile("", "{\"<pad>\": 0, \"<unk>\": 1, \"\xC3\xBC\": 2}");
  EXPECT_EQ(escaped.vocab, literal.vocab);
}

TEST(VocabProfile, MalformedUnicodeEscapeIsRejected) {
  using namespace sherpa_onnx::ctc_alignment;
  for (const std::string bad : {std::string("{\"<pad>\": 0, \"\\u00e\": 1}"),
                                std::string("{\"<pad>\": 0, \"\\u00zz\": 1}"),
                                std::string("{\"<pad>\": 0, \"\\x\": 1}")}) {
    EXPECT_THROW(ResolveVocabProfile("", bad), std::runtime_error) << bad;
  }
}

TEST(VocabProfile, AUtf8ByteOrderMarkInFrontIsSkipped) {
  using namespace sherpa_onnx::ctc_alignment;
  const std::string vocab_json = "\xEF\xBB\xBF{\"<pad>\": 0, \"<unk>\": 1, \"a\": 2}";
  const AlignmentVocabProfile profile = ResolveVocabProfile("", vocab_json);
  EXPECT_EQ(profile.vocab.at("a"), 2);
  EXPECT_EQ(profile.vocab.size(), 3u);
}

TEST(VocabProfile, DefaultBakedEnglishUppercase) {
  using namespace sherpa_onnx::ctc_alignment;
  const AlignmentVocabProfile profile = ResolveVocabProfile("", "");
  EXPECT_EQ(profile.blankId, 0);
  EXPECT_EQ(profile.wordDelimiterId, 4);
  EXPECT_EQ(profile.caseMode, CaseMode::kUpper);

  const BuiltTokens built = BuildTokens("hi there", profile);
  ASSERT_FALSE(built.ids.empty());
  for (const auto& d : built.display) {
    if (d == "|") {
      continue;
    }
    for (char c : d) {
      EXPECT_TRUE(c < 'a' || c > 'z') << d;
    }
  }
}

// ---------------------------------------------------------------------------
// Real EN golden (wav2vec2-base-960h-int8)
// ---------------------------------------------------------------------------

/** ALIGNMENT_MODEL_DIR as given (set but possibly unusable), or "" when unset. */
std::string ExplicitAlignmentModelDir() {
  const char* env = std::getenv("ALIGNMENT_MODEL_DIR");
  return (env != nullptr && env[0] != '\0') ? std::string(env) : std::string();
}

std::string ResolveAlignmentModelDir() {
  const std::string explicit_dir = ExplicitAlignmentModelDir();
  if (!explicit_dir.empty()) {
    return explicit_dir;
  }
  const char* candidates[] = {
      "build/alignment-models/wav2vec2-base-960h-int8",
      "dist/alignment-models/wav2vec2-base-960h-int8",
  };
  for (const char* c : candidates) {
    if (fs::is_directory(c)) {
      return c;
    }
  }
  return {};
}

bool AlignmentPackLooksValid(const std::string& dir) {
  return fs::exists(dir + "/model.onnx");
}

std::string NormAlignText(std::string s) {
  static const std::regex ws(R"(\s+)");
  s = std::regex_replace(s, ws, "");
  return s;
}

std::string TrimCopy(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
    s.pop_back();
  }
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r')) {
    ++i;
  }
  return s.substr(i);
}

/** Minimal parser for {"words":[{"text":"...","start_s":1.2,"end_s":1.4},...]} */
struct GoldenWord {
  std::string text;
  double start_s = 0.0;
  double end_s = 0.0;
};

std::vector<GoldenWord> ParseGoldenWords(const std::string& json) {
  std::vector<GoldenWord> out;
  size_t pos = 0;
  while (true) {
    const size_t tkey = json.find("\"text\"", pos);
    if (tkey == std::string::npos) {
      break;
    }
    const size_t q0 = json.find('"', json.find(':', tkey) + 1);
    if (q0 == std::string::npos) {
      break;
    }
    size_t q1 = q0 + 1;
    while (q1 < json.size() && json[q1] != '"') {
      if (json[q1] == '\\') {
        q1 += 2;
      } else {
        ++q1;
      }
    }
    GoldenWord w;
    w.text = json.substr(q0 + 1, q1 - q0 - 1);

    const size_t skey = json.find("\"start_s\"", q1);
    const size_t ekey = json.find("\"end_s\"", q1);
    if (skey == std::string::npos || ekey == std::string::npos) {
      break;
    }
    w.start_s = std::stod(json.substr(json.find(':', skey) + 1));
    w.end_s = std::stod(json.substr(json.find(':', ekey) + 1));
    out.push_back(w);
    pos = ekey + 1;
  }
  return out;
}

std::string FormatGoldenJson(
    const sherpa_onnx::ctc_alignment::CtcAlignmentResult& result) {
  std::ostringstream o;
  o << std::setprecision(6) << std::fixed;
  o << "{\"words\":[";
  for (size_t i = 0; i < result.words.size(); ++i) {
    if (i) {
      o << ',';
    }
    const auto& w = result.words[i];
    o << "{\"text\":\"" << w.text << "\",\"start_s\":" << w.start_s
      << ",\"end_s\":" << w.end_s << '}';
  }
  o << "]}";
  return o.str();
}

TEST(CtcAlignmentGolden, ZeroEnMatchesExpectedWords) {
  using namespace sherpa_onnx::ctc_alignment;

  const std::string model_dir = ResolveAlignmentModelDir();
  if (!ExplicitAlignmentModelDir().empty() && !AlignmentPackLooksValid(model_dir)) {
    FAIL() << "ALIGNMENT_MODEL_DIR is set to '" << model_dir
           << "' but it has no model.onnx.";
  }
  if (model_dir.empty() || !AlignmentPackLooksValid(model_dir)) {
    GTEST_SKIP() << "wav2vec2-base-960h-int8 pack not found. Set ALIGNMENT_MODEL_DIR or unpack:\n"
              "  tar xjf dist/alignment-models/wav2vec2-base-960h-int8.tar.bz2 "
              "-C build/alignment-models\n"
              "  # or download:\n"
              "  curl -fsSL -o /tmp/wav2vec2-base-960h-int8.tar.bz2 \\\n"
              "    https://github.com/XDcobra/react-native-sherpa-onnx/releases/"
              "download/alignment-models/wav2vec2-base-960h-int8.tar.bz2\n"
              "  mkdir -p build/alignment-models && "
              "tar xjf /tmp/wav2vec2-base-960h-int8.tar.bz2 -C build/alignment-models";
  }

  const std::string model_path = model_dir + "/model.onnx";
  const std::string wav_path = RepoRelativeFixture("alignment/0-en.wav");
  const std::string text_path = RepoRelativeFixture("alignment/0-en.txt");
  const std::string expected_path = RepoRelativeFixture("alignment/expected/0-en.json");

  const std::string transcript = TrimCopy(ReadWholeFile(text_path));
  ASSERT_FALSE(transcript.empty());

  std::vector<float> samples;
  int32_t rate = 0;
  ASSERT_TRUE(ReadWavPcmMonoFloat(wav_path, &samples, &rate)) << wav_path;
  ASSERT_GT(samples.size(), 0u);
  ASSERT_GT(rate, 0);
  const double duration_s =
      static_cast<double>(samples.size()) / static_cast<double>(rate);

  const auto session = CtcAlignmentSession::Create(model_path, /*vocab_json_utf8=*/"");
  CtcAlignmentResult result =
      session->Align(transcript, samples.data(), samples.size(), rate);

  ASSERT_FALSE(result.words.empty());
  for (size_t i = 0; i < result.words.size(); ++i) {
    EXPECT_GE(result.words[i].start_s, 0.0);
    EXPECT_GE(result.words[i].end_s, result.words[i].start_s);
    EXPECT_LE(result.words[i].end_s, duration_s + 0.05);
    if (i + 1 < result.words.size()) {
      EXPECT_LE(result.words[i].start_s, result.words[i + 1].start_s + 1e-6);
    }
  }

  std::string joined;
  for (size_t i = 0; i < result.words.size(); ++i) {
    if (i) {
      joined.push_back(' ');
    }
    joined += result.words[i].text;
  }
  EXPECT_EQ(NormAlignText(joined), NormAlignText(transcript));

  if (const char* dump = std::getenv("ALIGNMENT_DUMP_GOLDEN")) {
    if (dump[0] != '\0') {
      std::ofstream out(dump);
      ASSERT_TRUE(out) << "cannot write " << dump;
      out << FormatGoldenJson(result) << '\n';
      // Bootstrap mode: write golden and stop before comparing to expected file.
      return;
    }
  }

  const std::string expected_json = ReadWholeFile(expected_path);
  const auto expected = ParseGoldenWords(expected_json);
  ASSERT_EQ(result.words.size(), expected.size());
  constexpr double kTolS = 0.05;
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(result.words[i].text, expected[i].text) << "word index " << i;
    EXPECT_NEAR(result.words[i].start_s, expected[i].start_s, kTolS) << "word " << i;
    EXPECT_NEAR(result.words[i].end_s, expected[i].end_s, kTolS) << "word " << i;
  }
}

}  // namespace

// ---- the session is an object: created by the engine, freed with it ---------------------

namespace {
struct TempCopy {
  std::string path;
  explicit TempCopy(const std::string& from, const char* name)
      : path((std::filesystem::temp_directory_path() / name).string()) {
    std::filesystem::copy_file(from, path, std::filesystem::copy_options::overwrite_existing);
  }
  ~TempCopy() { std::filesystem::remove(path); }
};

std::string Joined(const sherpa_onnx::ctc_alignment::CtcAlignmentResult& r) {
  std::ostringstream out;
  for (const auto& w : r.words) out << w.text << '@' << w.start_s << '-' << w.end_s << ' ';
  return out.str();
}
}  // namespace

// create, run twice, destroy: the second run reuses the session the create built.
TEST(CtcAlignmentSessionObject, CreateRunTwiceAndDestroy) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  std::weak_ptr<CtcAlignmentSession> weak;
  {
    auto session = CtcAlignmentSession::Create(in.model, in.vocab, "cpu", 1);
    weak = session;
    const auto first = session->Align("A", in.samples.data(), in.samples.size(), 16000);
    const auto second = session->Align("A", in.samples.data(), in.samples.size(), 16000);
    ASSERT_FALSE(first.words.empty());
    EXPECT_EQ(Joined(first), Joined(second));
    EXPECT_EQ(session->ExecutionProvider(), "cpu");
  }
  // Nothing process-wide keeps the session: the last reference frees it.
  EXPECT_TRUE(weak.expired());
}

// Two engines, two models: alternating runs neither rebuild nor disturb each other, and freeing
// one leaves the other usable.
TEST(CtcAlignmentSessionObject, TwoSessionsWithDifferentModelsAlternate) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  TempCopy other_model(in.model, "ctc_alignment_host_test_other.onnx");
  auto a = CtcAlignmentSession::Create(in.model, in.vocab);
  auto b = CtcAlignmentSession::Create(other_model.path, in.vocab, "cpu", 2);

  const std::string expected = Joined(a->Align("A", in.samples.data(), in.samples.size(), 16000));
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(Joined(a->Align("A", in.samples.data(), in.samples.size(), 16000)), expected);
    EXPECT_EQ(Joined(b->Align("A", in.samples.data(), in.samples.size(), 16000)), expected);
  }
  a.reset();
  EXPECT_EQ(Joined(b->Align("A", in.samples.data(), in.samples.size(), 16000)), expected);
}

// ---- the engine registry (common/init/SoEngineRegistry.h) holds the per-engine session ---
namespace {

using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
using sherpaonnx::AlignmentEngine;
using sherpaonnx::AlignmentEngineConfig;
using sherpaonnx::SoEngineRegistry;
using sherpaonnx::SoRegistryStatus;

AlignmentEngineConfig ConfigOf(const TinyAlignmentInput& in, int32_t threads = 0) {
  AlignmentEngineConfig config;
  config.hasModel = true;
  config.modelPath = in.model;
  config.numThreads = threads;
  return config;
}

// The load of the registry: the engine loads its own session (no model: none).
bool LoadEngine(AlignmentEngine& engine, const AlignmentEngineConfig& config) {
  return engine.Initialize(config).success;
}

}  // namespace

// The registry hands out leases on the engine; a destroy while a call holds one only drops the
// registry's reference (the deferred free), the call finishes on a live session and the last
// lease frees it. Nothing process-wide keeps the session.
TEST(AlignmentEngineRegistry, ADestroyWhileACallHoldsTheLeaseFreesTheSessionWhenTheCallEnds) {
  TinyAlignmentInput in;
  SoEngineRegistry<AlignmentEngine> registry;
  ASSERT_EQ(registry.reinit("host-test-engine", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); }),
            SoRegistryStatus::kOk);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  auto lease = registry.acquire("host-test-engine", &status);
  ASSERT_TRUE(lease);
  ASSERT_NE(lease->session, nullptr);
  std::weak_ptr<CtcAlignmentSession> weak = lease->session;

  EXPECT_EQ(registry.remove("host-test-engine"), SoRegistryStatus::kOk);  // at once, never busy
  registry.acquire("host-test-engine", &status);
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_FALSE(weak.expired());  // the call still holds its lease
  EXPECT_FALSE(lease->RequireSession().Align("A", in.samples.data(), in.samples.size(), 16000).words.empty());
  lease.reset();
  EXPECT_TRUE(weak.expired());  // the last lease freed the session
  EXPECT_EQ(registry.remove("host-test-engine"), SoRegistryStatus::kNotFound);
}

// An engine without a model is registered with a null session: the modes that need none lease it,
// the accurate one answers ALIGNMENT_MODEL_MISSING (not an instance-not-found).
TEST(AlignmentEngineRegistry, AnEngineWithoutAModelLeasesAndAnswersModelMissing) {
  SoEngineRegistry<AlignmentEngine> registry;
  const AlignmentEngineConfig none;
  ASSERT_EQ(registry.reinit("host-test-no-model", [&](AlignmentEngine& e) { return LoadEngine(e, none); }),
            SoRegistryStatus::kOk);
  SoRegistryStatus status = SoRegistryStatus::kNotFound;
  auto lease = registry.acquire("host-test-no-model", &status);
  ASSERT_TRUE(lease);
  EXPECT_EQ(status, SoRegistryStatus::kOk);
  EXPECT_EQ(lease->session, nullptr);
  EXPECT_FALSE(lease->hasModel());
  try {
    lease->RequireSession();
    FAIL() << "an engine without a model has no session";
  } catch (const SoCodedError& e) {
    EXPECT_EQ(e.code(), "ALIGNMENT_MODEL_MISSING") << e.what();
  }
  lease.reset();
  EXPECT_EQ(registry.remove("host-test-no-model"), SoRegistryStatus::kOk);
}

// Initialize reports what happened (never throws): the provider that runs and the attempt report on
// success, the failure kind and the report on a failed load, the invariant that a config breaks.
TEST(AlignmentEngineInitialize, ReportsTheProviderTheFailureKindAndTheBrokenInvariant) {
  TinyAlignmentInput in;
  AlignmentEngine engine;
  const auto ok = engine.Initialize(ConfigOf(in));
  ASSERT_TRUE(ok.success) << ok.error;
  EXPECT_EQ(ok.executionProvider, "cpu");
  EXPECT_FALSE(ok.providerReport.empty());
  ASSERT_NE(engine.session, nullptr);
  EXPECT_EQ(engine.execution_provider, "cpu");

  // A second Initialize releases the first session before it builds the next one.
  std::weak_ptr<CtcAlignmentSession> first = engine.session;
  AlignmentEngineConfig missing;
  missing.hasModel = true;
  missing.modelPath = "/no/such/model.onnx";
  const auto failed = engine.Initialize(missing);
  EXPECT_FALSE(failed.success);
  EXPECT_FALSE(failed.outOfMemory);
  EXPECT_FALSE(failed.providerFailed);
  EXPECT_FALSE(failed.error.empty());
  EXPECT_NE(failed.providerReport.find("\"kind\":\"init_failed\""), std::string::npos) << failed.providerReport;
  EXPECT_TRUE(first.expired());
  EXPECT_EQ(engine.session, nullptr);

  AlignmentEngineConfig broken = ConfigOf(in, -1);
  const auto invalid = engine.Initialize(broken);
  EXPECT_FALSE(invalid.success);
  EXPECT_NE(invalid.error.find("numThreads"), std::string::npos) << invalid.error;
  EXPECT_TRUE(invalid.providerReport.empty());

  // No model: success with no session and no provider.
  const auto none = engine.Initialize(AlignmentEngineConfig{});
  EXPECT_TRUE(none.success);
  EXPECT_EQ(engine.session, nullptr);
  EXPECT_EQ(none.executionProvider, "");
}

// A model load that fails leaves a registered id uninitialized: every use is not found, and a later
// init of the id works. A first failed init leaves nothing behind.
TEST(AlignmentEngineRegistry, AFailedLoadLeavesTheIdWithoutAnEngine) {
  TinyAlignmentInput in;
  SoEngineRegistry<AlignmentEngine> registry;
  AlignmentEngineConfig bad;
  bad.hasModel = true;
  bad.modelPath = "/no/such/model.onnx";
  EXPECT_EQ(registry.reinit("host-test-fail", [&](AlignmentEngine& e) { return LoadEngine(e, bad); }),
            SoRegistryStatus::kLoadFailed);
  EXPECT_FALSE(registry.registered("host-test-fail"));

  ASSERT_EQ(registry.reinit("host-test-fail", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); }),
            SoRegistryStatus::kOk);
  EXPECT_EQ(registry.reinit("host-test-fail", [&](AlignmentEngine& e) { return LoadEngine(e, bad); }),
            SoRegistryStatus::kLoadFailed);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(registry.acquire("host-test-fail", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_TRUE(registry.registered("host-test-fail"));
  ASSERT_EQ(registry.reinit("host-test-fail", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); }),
            SoRegistryStatus::kOk);
  EXPECT_TRUE(registry.acquire("host-test-fail"));
  registry.removeAll();
}

// A re-init waits for the leases of the old engine (the new model must not load next to a model that
// is in use) and answers busy when they do not end; the old engine stays usable then.
TEST(AlignmentEngineRegistry, AReinitWhileALeaseIsHeldAnswersBusyAndKeepsTheOldEngine) {
  TinyAlignmentInput in;
  SoEngineRegistry<AlignmentEngine> registry(std::chrono::milliseconds(150));
  ASSERT_EQ(registry.reinit("host-test-busy", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); }),
            SoRegistryStatus::kOk);
  auto lease = registry.acquire("host-test-busy");
  ASSERT_TRUE(lease);
  EXPECT_EQ(registry.reinit("host-test-busy", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in, 2)); }),
            SoRegistryStatus::kBusy);
  EXPECT_FALSE(lease->RequireSession().Align("A", in.samples.data(), in.samples.size(), 16000).words.empty());
  lease.reset();
  EXPECT_TRUE(registry.acquire("host-test-busy"));  // the old engine is usable
  EXPECT_EQ(registry.reinit("host-test-busy", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in, 2)); }),
            SoRegistryStatus::kOk);
  registry.removeAll();
}

// A load waits for the deferred release of a destroyed engine that a long run still holds (the
// destroyed model must not sit in memory next to the next one), then loads.
TEST(AlignmentEngineRegistry, ALoadWaitsForTheDeferredReleaseOfADestroyedEngine) {
  TinyAlignmentInput in;
  SoEngineRegistry<AlignmentEngine> registry;
  ASSERT_EQ(registry.reinit("host-test-old", [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); }),
            SoRegistryStatus::kOk);
  auto lease = registry.acquire("host-test-old");
  ASSERT_TRUE(lease);
  std::weak_ptr<CtcAlignmentSession> weak = lease->session;
  ASSERT_EQ(registry.remove("host-test-old"), SoRegistryStatus::kOk);

  std::atomic<bool> loadedNew{false};
  std::atomic<bool> oldFreedAtLoad{false};
  std::thread loader([&] {
    registry.reinit("host-test-new", [&](AlignmentEngine& e) {
      oldFreedAtLoad = weak.expired();  // the load runs after the old session is freed
      loadedNew = true;
      return LoadEngine(e, ConfigOf(in));
    });
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  EXPECT_FALSE(loadedNew.load()) << "the load must wait for the deferred release";
  lease.reset();  // the run ends: the destroyed engine is freed, the load goes on
  loader.join();
  EXPECT_TRUE(loadedNew.load());
  EXPECT_TRUE(oldFreedAtLoad.load());
  registry.removeAll();
}


// Invalid options are rejected at create, before anything is built.
TEST(CtcAlignmentSessionObject, InvalidThreadCountIsRejectedAtCreate) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    CtcAlignmentSession::Create(in.model, in.vocab, "cpu", -1, &info);
    FAIL() << "numThreads -1 must be rejected";
  } catch (const SoCodedError& e) {
    EXPECT_EQ(e.code(), "ALIGNMENT_INVALID_ARGUMENT") << e.what();
  } catch (const std::exception& e) {
    ADD_FAILURE() << "expected a coded ALIGNMENT_INVALID_ARGUMENT: " << e.what();
  }
  EXPECT_TRUE(info.report.empty()) << info.report;
  // A good create right after is unaffected.
  EXPECT_NE(CtcAlignmentSession::Create(in.model, in.vocab, "cpu", 0), nullptr);
}

// A failed build leaves nothing behind (the next create builds a fresh session) and names the
// right code: a bad model is an init failure, not a provider failure, when the last attempt is cpu.
TEST(CtcAlignmentSessionObject, FailedBuildIsAnInitFailureAndLeavesNothingBehind) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  sherpa_onnx::ctc_alignment::ProviderInfo info;
  try {
    CtcAlignmentSession::Create("/no/such/model.onnx", in.vocab, "cpu", 0, &info);
    FAIL() << "a missing model must not create a session";
  } catch (const SoCodedError& e) {
    EXPECT_EQ(e.code(), "ALIGNMENT_INIT_FAILED") << e.what();
  } catch (const std::exception& e) {
    ADD_FAILURE() << "expected a coded ALIGNMENT_INIT_FAILED: " << e.what();
  }
  EXPECT_NE(info.report.find("\"kind\":\"init_failed\""), std::string::npos) << info.report;

  auto session = CtcAlignmentSession::Create(in.model, in.vocab, "cpu");
  EXPECT_FALSE(session->Align("A", in.samples.data(), in.samples.size(), 16000).words.empty());
}

// A run on one thread while another thread destroys, re-inits or shuts down the engine: every run
// holds its own lease, so each one finishes on a live session and the session is freed by whoever
// lets go last. Meant for the sanitizer builds (ASan / TSan) as well.
TEST(AlignmentEngineRegistry, RunsRaceDestroyReinitAndShutdownOfTheirEngine) {
  TinyAlignmentInput in;
  SoEngineRegistry<AlignmentEngine> registry(std::chrono::milliseconds(2000));
  const std::string id = "host-test-race-engine";
  const std::string other_id = "host-test-race-other";
  const auto load = [&](AlignmentEngine& e) { return LoadEngine(e, ConfigOf(in)); };
  ASSERT_EQ(registry.reinit(id, load), SoRegistryStatus::kOk);
  ASSERT_EQ(registry.reinit(other_id, load), SoRegistryStatus::kOk);

  std::atomic<bool> stop{false};
  std::atomic<int> runs{0};
  std::atomic<int> failures{0};
  const auto runner = [&](const std::string& target) {
    while (!stop.load()) {
      auto lease = registry.acquire(target);
      if (!lease) continue;  // destroyed or being re-initialised: nothing to run
      try {
        if (lease->RequireSession().Align("A", in.samples.data(), in.samples.size(), 16000).words.empty()) {
          failures.fetch_add(1);
        }
        runs.fetch_add(1);
      } catch (...) {
        failures.fetch_add(1);
      }
    }
  };
  std::thread run_a(runner, id);
  std::thread run_b(runner, id);
  std::thread other_runner(runner, other_id);

  // The destroyer: re-init, remove and re-add the engine many times while the runners go. A re-init
  // that finds a lease held waits for it (or answers busy), a destroy never waits.
  for (int i = 0; i < 40; ++i) {
    switch (i % 4) {
      case 0:
      case 2: {
        const SoRegistryStatus s = registry.reinit(id, load);
        EXPECT_TRUE(s == SoRegistryStatus::kOk || s == SoRegistryStatus::kBusy) << static_cast<int>(s);
        break;
      }
      case 1:
        registry.remove(id);
        break;
      default:
        registry.remove(id);
        EXPECT_EQ(registry.remove(id), SoRegistryStatus::kNotFound);  // twice is not found
        break;
    }
    std::this_thread::yield();
  }
  registry.reinit(id, load);
  while (runs.load() < 20) std::this_thread::yield();
  registry.removeAll();  // the module goes away while the runners still loop
  stop.store(true);
  run_a.join();
  run_b.join();
  other_runner.join();

  EXPECT_EQ(failures.load(), 0);
  EXPECT_GE(runs.load(), 20);
  EXPECT_FALSE(registry.acquire(id));
  EXPECT_FALSE(registry.acquire(other_id));
}


// An explicit vocabulary that does not parse (or is empty) is an init failure, not a silent switch
// to the English defaults; no session is created and a good vocabulary right after still works.
TEST(CtcAlignmentSessionObject, AnExplicitVocabularyThatIsNotUsableIsAnInitFailure) {
  using sherpa_onnx::ctc_alignment::CtcAlignmentSession;
  TinyAlignmentInput in;
  for (const std::string bad : {std::string("not json"), std::string("{\"a\": "),
                                std::string("[1, 2]"), std::string("{}")}) {
    sherpa_onnx::ctc_alignment::ProviderInfo info;
    try {
      CtcAlignmentSession::Create(in.model, bad, "cpu", 0, &info);
      FAIL() << "vocabulary '" << bad << "' must not create a session";
    } catch (const SoCodedError& e) {
      EXPECT_EQ(e.code(), "ALIGNMENT_INIT_FAILED") << e.what();
    } catch (const std::exception& e) {
      ADD_FAILURE() << "expected a coded ALIGNMENT_INIT_FAILED: " << e.what();
    }
    // Rejected before the attempt list: no attempts to report.
    EXPECT_TRUE(info.report.empty()) << info.report;
  }
  EXPECT_NE(CtcAlignmentSession::Create(in.model, in.vocab, "cpu"), nullptr);
}

// A vocabulary file that was named but is empty (a download cut off at 0 bytes) is an init failure;
// it must not read as "no vocabulary" and fall back to the sidecar or the English defaults.
TEST(CtcAlignmentSessionObject, AnEmptyVocabularyFileIsAnInitFailure) {
  TinyAlignmentInput in;
  const fs::path dir = fs::temp_directory_path() / "ctc_alignment_host_test_empty_vocab";
  fs::create_directories(dir);
  const std::string empty = (dir / "empty.json").string();
  { std::ofstream out(empty, std::ios::binary); }
  try {
    sherpa_onnx::alignment::CreateAlignmentSession(in.model, empty, "cpu", 0, nullptr);
    FAIL() << "an empty vocabulary file must not create a session";
  } catch (const SoCodedError& e) {
    EXPECT_EQ(e.code(), "ALIGNMENT_INIT_FAILED") << e.what();
  } catch (const std::exception& e) {
    ADD_FAILURE() << "expected a coded ALIGNMENT_INIT_FAILED: " << e.what();
  }
  // A file that is not there keeps its own message; a vocabulary with content still works.
  EXPECT_THROW(sherpa_onnx::alignment::CreateAlignmentSession(in.model, (dir / "none.json").string(), "cpu", 0, nullptr),
               std::runtime_error);
  EXPECT_NE(sherpa_onnx::alignment::CreateAlignmentSession(
                in.model, RepoRelativeFixture("alignment/tiny_vocab.json"), "cpu", 0, nullptr),
            nullptr);
  fs::remove_all(dir);
}

// Without an explicit vocabulary a sidecar vocab.json that does not parse is still ignored: the
// English defaults apply (the sidecar was never named by the caller).
TEST(CtcAlignmentSessionObject, ASidecarVocabularyThatDoesNotParseFallsBackToTheDefaults) {
  using namespace sherpa_onnx::ctc_alignment;
  const fs::path dir = fs::temp_directory_path() / "ctc_alignment_host_test_sidecar";
  fs::create_directories(dir);
  {
    std::ofstream out(dir / "vocab.json");
    out << "not json";
  }
  const AlignmentVocabProfile profile = ResolveVocabProfile((dir / "model.onnx").string(), "");
  fs::remove_all(dir);
  EXPECT_FALSE(profile.vocab.empty());
  EXPECT_EQ(profile.caseMode, CaseMode::kUpper);
}
