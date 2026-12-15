/**
 * The preflight of an offline feature run (common/OfflineRunCodes.h): one check order, one empty
 * predicate and one code per condition, whichever module asks. The code rows themselves are
 * kept in step with the TypeScript catalog by src/__tests__/offlineBufferCodedErrors.test.ts.
 */
#include <cmath>
#include <limits>
#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "alignment/AlignmentOfflineInput.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

class OfflineRunFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("offline_run_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  void TearDown() override {
    for (const auto &id : audio_) pa_release_buffer(id);
    for (const auto &id : seg_) seg_release_buffer(id);
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  std::string Offline(size_t samples, int rate = 16000, int channels = 1) {
    std::string id, code, msg;
    if (samples == 0) {
      EXPECT_TRUE(pa_create_empty_offline(rate, 1, &id, &code, &msg)) << msg;
    } else {
      const std::vector<float> pcm(samples, 0.25f);
      std::string json;
      EXPECT_TRUE(pa_create_offline_from_samples(pcm.data(), pcm.size(), rate, channels, &json, &code, &msg))
          << msg;
      const auto at = json.find("off_");
      id = json.substr(at, json.find('"', at) - at);
    }
    audio_.push_back(id);
    return id;
  }
  std::string Live() {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg)) << msg;
    audio_.push_back(id);
    return id;
  }

  fs::path dir_;
  std::vector<std::string> audio_;
  std::vector<std::string> seg_;
};

const OfflineRunCodes &Codes() { return so_offline_run::kEnhancement; }

}  // namespace

TEST_F(OfflineRunFixture, AGoodInputPassesAndYieldsTheView) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), id, -1, -1, &view);
  EXPECT_FALSE(err) << (err.code ? err.code : "") << " " << err.message;
  EXPECT_EQ(view.count, 160u);
  EXPECT_EQ(view.sampleRate, 16000);
}

TEST_F(OfflineRunFixture, AMissingIdIsTheModulesNotFoundCode) {
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), "off_does_not_exist", -1, -1, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_NOT_FOUND");
  EXPECT_STREQ(err.bufferRole, "input");
}

TEST_F(OfflineRunFixture, ALiveIdIsTheModulesKindMismatchCode) {
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), Live(), -1, -1, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_KIND_MISMATCH");
  EXPECT_EQ(err.fail, BufFail::KindMismatch);
  // bufferKind names the kind the buffer is, not the kind the run asked for.
  EXPECT_STREQ(err.bufferKind, "liveAudio");
}

TEST_F(OfflineRunFixture, AnEmptyBufferIsTheModulesEmptyCode) {
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), Offline(0), -1, -1, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_EMPTY");
  EXPECT_EQ(err.fail, BufFail::Empty);
}

TEST_F(OfflineRunFixture, AnEmptyRangeIsEmptyToo) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), id, 40, 40, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_EMPTY");
}

TEST_F(OfflineRunFixture, AlignmentPcmSliceUsesSharedCodesAndExactBounds) {
  const std::string id = Offline(160);
  const std::string empty = Offline(0);
  const std::string live = Live();
  const struct {
    std::string buffer;
    int start;
    int end;
    const char *code;
  } cases[] = {
      {"off_missing", 0, 1, "ALIGNMENT_BUFFER_NOT_FOUND"},
      {live, 0, 1, "ALIGNMENT_BUFFER_KIND_MISMATCH"},
      {empty, -1, -1, "ALIGNMENT_BUFFER_EMPTY"},
      {empty, 0, 1, "ALIGNMENT_ANCHOR_OUT_OF_RANGE"},
      {id, 160, 161, "ALIGNMENT_ANCHOR_OUT_OF_RANGE"},
      {id, 159, 161, "ALIGNMENT_ANCHOR_OUT_OF_RANGE"},
      {id, 159, 160, nullptr},
  };
  for (const auto &sample : cases) {
    PaOfflineSampleView view;
    EXPECT_STREQ(sherpaonnx::alignment::AcquireAlignmentAudio(
                     sample.buffer, sample.start, sample.end, &view).code,
                 sample.code);
  }
}

TEST_F(OfflineRunFixture, OfflineMonoReadersRejectInterleavedPcm) {
  const auto stereo = Offline(160, 16000, 2);
  for (const auto* codes : so_offline_run::kTables) {
    SCOPED_TRACE(codes->bufferNotFound);
    PaOfflineSampleView view;
    auto err = so_acquire_offline_input(*codes, stereo, -1, -1, &view);
    EXPECT_STREQ(err.code, "AUDIO_INVALID_ARGUMENT");
    EXPECT_EQ(err.fail, BufFail::ChannelCountMismatch);
    EXPECT_EQ(view.data, nullptr);
    bool rangeEmpty = false;
    err = so_acquire_offline_input(*codes, stereo, SoSampleRange{true, 160, 160}, &view, &rangeEmpty);
    EXPECT_STREQ(err.code, "AUDIO_INVALID_ARGUMENT");
    EXPECT_FALSE(rangeEmpty);
  }
  PaOfflineSampleView view;
  EXPECT_STREQ(sherpaonnx::alignment::AcquireAlignmentAudio(stereo, 0, 80, &view).code,
               "AUDIO_INVALID_ARGUMENT");
}

TEST_F(OfflineRunFixture, ABadRangeKeepsTheAudioCode) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(Codes(), id, 10, -1, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "AUDIO_INVALID_ARGUMENT");
}

TEST_F(OfflineRunFixture, TheEmptyCodeOfLanguageIdentificationKeepsItsCatalogValue) {
  PaOfflineSampleView view;
  const SoError err = so_acquire_offline_input(so_offline_run::kLanguageId, Offline(0), -1, -1, &view);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "LANGUAGE_ID_AUDIO_BUFFER_EMPTY");
}

// The caller range is clamped once, in C++ (so_clamp_sample_range): floor, start in [0, total], end in
// [start, total]; a range without a sample is not an error but `rangeEmpty`.
TEST(SampleRangeClamp, TableOfRanges) {
  struct Row {
    bool has;
    double start;
    double end;
    int total;
    bool nonEmpty;
    int wantStart;
    int wantEnd;
  };
  const double nan = std::nan("");
  const double inf = std::numeric_limits<double>::infinity();
  const Row rows[] = {
      {false, 0, 0, 160, true, -1, -1},         // both omitted: the whole buffer
      {true, 10, 50, 160, true, 10, 50},        // inside
      {true, -20, 50, 160, true, 0, 50},        // negative start is 0, never "whole buffer"
      {true, 10.9, 50.9, 160, true, 10, 50},    // floored
      {true, 100, 500, 160, true, 100, 160},    // end past the end
      {true, 300, 500, 160, false, 160, 160},   // start past the end
      {true, 50, 10, 160, false, 50, 50},       // end before start
      {true, 40, 40, 160, false, 40, 40},       // empty
      {true, nan, nan, 160, false, 0, 0},       // not a number counts as 0
      {true, 0, inf, 160, true, 0, 160},        // infinite end
      {true, -inf, 20, 160, true, 0, 20},       // infinite start
  };
  for (const Row &r : rows) {
    SoSampleRange range;
    range.has = r.has;
    range.start = r.start;
    range.end = r.end;
    int start = 99;
    int end = 99;
    EXPECT_EQ(so_clamp_sample_range(range, r.total, &start, &end), r.nonEmpty)
        << r.start << ".." << r.end;
    EXPECT_EQ(start, r.wantStart) << r.start << ".." << r.end;
    EXPECT_EQ(end, r.wantEnd) << r.start << ".." << r.end;
  }
}

TEST_F(OfflineRunFixture, ARangeIsClampedByTheAcquire) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  bool rangeEmpty = true;
  SoSampleRange range;
  range.has = true;
  range.start = -5;
  range.end = 1000;
  SoError err = so_acquire_offline_input(Codes(), id, range, &view, &rangeEmpty);
  EXPECT_FALSE(err);
  EXPECT_FALSE(rangeEmpty);
  EXPECT_EQ(view.count, 160u);
  range.start = 40;
  range.end = 100;
  view = PaOfflineSampleView{};
  err = so_acquire_offline_input(Codes(), id, range, &view, &rangeEmpty);
  EXPECT_FALSE(err);
  EXPECT_EQ(view.count, 60u);
}

TEST_F(OfflineRunFixture, ARangeWithoutASampleIsNotAnError) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  bool rangeEmpty = false;
  SoSampleRange range;
  range.has = true;
  range.start = 200;
  range.end = 300;
  const SoError err = so_acquire_offline_input(Codes(), id, range, &view, &rangeEmpty);
  EXPECT_FALSE(err);
  EXPECT_TRUE(rangeEmpty);
  EXPECT_EQ(view.count, 0u);
  EXPECT_EQ(view.sampleRate, 16000);
}

TEST_F(OfflineRunFixture, ARangeOnAnEmptyBufferIsTheEmptyCode) {
  PaOfflineSampleView view;
  bool rangeEmpty = false;
  SoSampleRange range;
  range.has = true;
  range.start = 0;
  range.end = 10;
  const SoError err = so_acquire_offline_input(Codes(), Offline(0), range, &view, &rangeEmpty);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_EMPTY");
}

TEST_F(OfflineRunFixture, ARangeWithoutRangeIsTheWholeBuffer) {
  const std::string id = Offline(160);
  PaOfflineSampleView view;
  bool rangeEmpty = true;
  const SoError err = so_acquire_offline_input(Codes(), id, SoSampleRange{}, &view, &rangeEmpty);
  EXPECT_FALSE(err);
  EXPECT_FALSE(rangeEmpty);
  EXPECT_EQ(view.count, 160u);
}

TEST_F(OfflineRunFixture, EveryModuleRowHasTheThreeInputCodesInItsOwnNamespace) {
  const char *prefixes[] = {"STT",        "AUDIO_TAGGING", "LANGUAGE_ID", "SPEAKER_EMBEDDING",
                            "SEPARATION", "ENHANCEMENT",   "DIARIZATION", "TTS",
                            "VAD",        "ALIGNMENT"};
  for (int i = 0; i < static_cast<int>(OfflineRunId::Count); ++i) {
    const OfflineRunCodes *row = so_offline_run_codes_for(i);
    ASSERT_NE(row, nullptr) << i;
    ASSERT_NE(row->bufferNotFound, nullptr);
    ASSERT_NE(row->bufferKindMismatch, nullptr);
    ASSERT_NE(row->bufferEmpty, nullptr);
    const std::string prefix = std::string(prefixes[i]) + "_";
    EXPECT_EQ(std::string(row->bufferNotFound).rfind(prefix, 0), 0u) << row->bufferNotFound;
    EXPECT_EQ(std::string(row->bufferKindMismatch).rfind(prefix, 0), 0u) << row->bufferKindMismatch;
    EXPECT_EQ(std::string(row->bufferEmpty).rfind(prefix, 0), 0u) << row->bufferEmpty;
  }
  EXPECT_EQ(so_offline_run_codes_for(-1), nullptr);
  EXPECT_EQ(so_offline_run_codes_for(static_cast<int>(OfflineRunId::Count)), nullptr);
}

TEST_F(OfflineRunFixture, AnOutputThatIsEmptyAndInMemoryPasses) {
  EXPECT_FALSE(so_check_offline_audio_out(Codes(), Offline(0), true));
}

TEST_F(OfflineRunFixture, AnOutputThatAlreadyHoldsSamplesIsOutputNotEmpty) {
  const SoError err = so_check_offline_audio_out(Codes(), Offline(32), true);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_OUTPUT_NOT_EMPTY");
  EXPECT_EQ(err.fail, BufFail::OutputNotEmpty);
  EXPECT_STREQ(err.bufferRole, "output");
}

// A module without an output code row never produces a failure with a null code (it would read as a success).
TEST_F(OfflineRunFixture, ARefusedOutputOfAModuleWithoutAnOutputCodeStillCarriesACode) {
  const SoError err = so_check_offline_audio_out(so_offline_run::kStt, Offline(32), true);
  ASSERT_TRUE(err);
  EXPECT_EQ(err.fail, BufFail::OutputNotEmpty);
  EXPECT_STREQ(err.code, "STT_BUFFER_KIND_MISMATCH");
}

TEST_F(OfflineRunFixture, TheOutputOfTtsKeepsItsOwnPopulatedCode) {
  const SoError err = so_check_offline_audio_out(so_offline_run::kTts, Offline(32), true);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "TTS_AUDIO_OUT_ALREADY_POPULATED");
}

TEST_F(OfflineRunFixture, AnOutputOfTheWrongKindOrMissingUsesTheInputCodes) {
  SoError err = so_check_offline_audio_out(Codes(), Live(), true);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_KIND_MISMATCH");
  err = so_check_offline_audio_out(Codes(), "off_nope", true);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_NOT_FOUND");
}

TEST_F(OfflineRunFixture, AFileBackedOutputIsRejectedOnEveryPlatform) {
  // A buffer that maps a file is not an in-memory output, whatever it holds.
  const fs::path f32 = dir_ / "mapped.f32";
  {
    const std::vector<float> pcm(2048, 0.5f);
    FILE *f = fopen(f32.c_str(), "wb");
    ASSERT_NE(f, nullptr);
    fwrite(pcm.data(), sizeof(float), pcm.size(), f);
    fclose(f);
  }
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_offline_from_f32_file(f32.string(), 16000, 1, &id, &code, &msg)) << msg;
  audio_.push_back(id);
  const auto entry = pa_get_offline_entry(id);
  ASSERT_NE(entry, nullptr);
  if (entry->isMmapBacked()) {
    const SoError err = so_check_offline_audio_out(Codes(), id, true);
    ASSERT_TRUE(err);
    EXPECT_STREQ(err.code, "ENHANCEMENT_OUTPUT_NOT_EMPTY");
  }
}

TEST_F(OfflineRunFixture, TheInputIsCheckedBeforeTheOutput) {
  const SoError err = so_preflight_offline_audio(Codes(), Offline(0), -1, -1, Offline(32), true);
  ASSERT_TRUE(err);
  EXPECT_STREQ(err.code, "ENHANCEMENT_BUFFER_EMPTY");
  const SoError second = so_preflight_offline_audio(Codes(), Offline(160), -1, -1, Offline(32), true);
  ASSERT_TRUE(second);
  EXPECT_STREQ(second.code, "ENHANCEMENT_OUTPUT_NOT_EMPTY");
  EXPECT_FALSE(so_preflight_offline_audio(Codes(), Offline(160), -1, -1, Offline(0), true));
  // A run without an output or without an input skips that buffer.
  EXPECT_FALSE(so_preflight_offline_audio(Codes(), Offline(160), -1, -1, "", false));
  EXPECT_FALSE(so_preflight_offline_audio(so_offline_run::kTts, "", -1, -1, Offline(0), true));
}

TEST_F(OfflineRunFixture, AnEmptyOfflineSegmentOutputPasses) {
  std::string id, err;
  ASSERT_TRUE(seg_create_empty_offline("", &id, &err)) << err;
  seg_.push_back(id);
  EXPECT_FALSE(so_check_offline_segment_out(so_offline_run::kVad, id));
}

TEST_F(OfflineRunFixture, APopulatedSegmentOutputIsRejectedWithTheSegmentStateCode) {
  std::string id, err;
  ASSERT_TRUE(seg_create_empty_offline("", &id, &err)) << err;
  seg_.push_back(id);
  ASSERT_TRUE(seg_offline_populate(id, {}, &err)) << err;
  // Populated with no segments is populated too (the run filled it, even if with nothing).
  SoError out = so_check_offline_segment_out(so_offline_run::kVad, id);
  ASSERT_TRUE(out);
  EXPECT_STREQ(out.code, "SEGMENT_INVALID_STATE");
  EXPECT_EQ(out.fail, BufFail::OutputNotEmpty);
  EXPECT_STREQ(out.bufferRole, "output");
  EXPECT_STREQ(out.bufferKind, "offlineSegment");
  // The same row for every module that has a segment output.
  for (const OfflineRunCodes *row :
       {&so_offline_run::kDiarization, &so_offline_run::kLanguageId,
        &so_offline_run::kSpeakerEmbedding, &so_offline_run::kAlignment}) {
    out = so_check_offline_segment_out(*row, id);
    ASSERT_TRUE(out);
    EXPECT_STREQ(out.code, "SEGMENT_INVALID_STATE");
  }
}

TEST_F(OfflineRunFixture, ASegmentOutputOfAnotherKindOrMissingUsesTheModulesCodes) {
  SoError out = so_check_offline_segment_out(so_offline_run::kVad, Offline(0));
  ASSERT_TRUE(out);
  EXPECT_STREQ(out.code, "VAD_BUFFER_KIND_MISMATCH");
  EXPECT_STREQ(out.bufferKind, "offlineAudio");
  out = so_check_offline_segment_out(so_offline_run::kVad, "seg_off_nope");
  ASSERT_TRUE(out);
  EXPECT_STREQ(out.code, "VAD_BUFFER_NOT_FOUND");
}

TEST_F(OfflineRunFixture, ThePreflightChecksTheSegmentOutputAfterTheAudioOutput) {
  std::string seg, err;
  ASSERT_TRUE(seg_create_empty_offline("", &seg, &err)) << err;
  seg_.push_back(seg);
  EXPECT_FALSE(so_preflight_offline_audio(so_offline_run::kVad, Offline(160), -1, -1, "", false, seg));
  ASSERT_TRUE(seg_offline_populate(seg, {}, &err)) << err;
  const SoError out =
      so_preflight_offline_audio(so_offline_run::kVad, Offline(160), -1, -1, "", false, seg);
  ASSERT_TRUE(out);
  EXPECT_STREQ(out.code, "SEGMENT_INVALID_STATE");
  // The input is still checked first.
  const SoError in =
      so_preflight_offline_audio(so_offline_run::kVad, Offline(0), -1, -1, "", false, seg);
  ASSERT_TRUE(in);
  EXPECT_STREQ(in.code, "VAD_BUFFER_EMPTY");
}
