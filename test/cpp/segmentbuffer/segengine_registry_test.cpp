/**
 * Host tests for shared SegEngine (no ORT, no device).
 *
 * Always-on: attach/detach, text_synthetic_auto, speech_energy_silence, continuous_frames.
 * Built with SHERPA_SEG_ENGINE_STUB_INFERENCE so VAD / pyannote stay unlinked.
 *
 * Build: cmake -S test/cpp -B test/cpp/build && cmake --build test/cpp/build --target segengine_host_test
 */
#include "AudioRegistry.h"
#include "PaResample.h"
#include "SegEngine.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

class SegEngineFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    cacheDir_ = fs::temp_directory_path() / ("segengine_host_" + std::to_string(::getpid()));
    fs::create_directories(cacheDir_);
    const std::string cache = cacheDir_.string();
    txt_configure_cache_dir(cache);
    pa_configure_cache_dir(cache);
    pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
    seg_configure_cache_dir(cache);
  }

  void TearDown() override {
    seg_engine_release_all();
    txt_release_all_entries();
    seg_release_all_entries();
    std::error_code ec;
    fs::remove_all(cacheDir_, ec);
  }

  std::string makeLiveText() {
    std::string id;
    std::string err;
    EXPECT_TRUE(txt_create_live(4096, 64, false, 0, "off", "", false, 0, &id, &err)) << err;
    return id;
  }

  std::string makeLiveAudio() {
    std::string id;
    std::string code;
    std::string err;
    EXPECT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &code, &err)) << err;
    return id;
  }

  fs::path cacheDir_;
};

TEST_F(SegEngineFixture, AttachDetachAndRejectDuplicate) {
  const std::string bufferId = makeLiveText();
  ASSERT_FALSE(bufferId.empty());
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 32;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
  EXPECT_FALSE(info.engineId.empty());
  EXPECT_EQ(info.domain, "text");
  EXPECT_EQ(info.state, "active");
  EXPECT_EQ(info.attachedBufferId, bufferId);

  SegEngineInfoSnapshot again;
  EXPECT_FALSE(seg_engine_attach(bufferId, "text", policy, &again, &code, &error));
  EXPECT_EQ(code, "SEGMENTATION_ENGINE_ALREADY_ATTACHED");

  SegEngineInfoSnapshot fetched;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error)) << error;
  EXPECT_EQ(fetched.engineId, info.engineId);

  EXPECT_FALSE(seg_engine_detach("missing-engine", false, &error));
  ASSERT_TRUE(seg_engine_detach(info.engineId, false, &error)) << error;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error));
  EXPECT_EQ(fetched.state, "detached");
  EXPECT_FALSE(seg_engine_detach(info.engineId, false, &error));
}

TEST_F(SegEngineFixture, AttachToMovedLiveAudioIdAnswersInvalidated) {
  const std::string bufferId = makeLiveAudio();
  ASSERT_FALSE(bufferId.empty());
  std::string code;
  std::string error;
  std::string offlineId;
  std::vector<float> samples(1600, 0.1f);
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, samples.data(), samples.size(), 16000, &code,
                                        &error))
      << error;
  ASSERT_TRUE(pa_finalize_live(bufferId, &code, &error)) << error;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(bufferId, 0, &offlineId, &code, &error)) << error;
  ASSERT_TRUE(pa_is_live_invalidated(bufferId));

  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  SegEngineInfoSnapshot info;
  EXPECT_FALSE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  // seg_fail prefixes the code; the bridges strip it before it reaches JS.
  EXPECT_EQ(error, "AUDIO_BUFFER_INVALIDATED: Input live audio buffer " + bufferId +
                       " was moved into an offline buffer and is no longer valid");

  SegEngineInfoSnapshot unknown;
  EXPECT_FALSE(seg_engine_attach("live_unknown", "speech", policy, &unknown, &code, &error));
  EXPECT_EQ(code, "SEGMENTATION_BUFFER_STATE_INVALID");

  // The moved id and the offline buffer it became are both released here.
  pa_release_buffer(bufferId);
  pa_release_buffer(offlineId);
}

TEST_F(SegEngineFixture, TextSyntheticCommitsOnLength) {
  const std::string bufferId = makeLiveText();
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 5;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;

  auto live = txt_get_live_entry(bufferId);
  ASSERT_TRUE(live);
  live->writePartial("abcdefgh");
  EXPECT_EQ(live->segmentCount(), 1);
  EXPECT_EQ(live->snapshotText(), "fgh");

  ASSERT_TRUE(seg_engine_flush(info.engineId, &error));
  EXPECT_EQ(live->segmentCount(), 2);
  EXPECT_TRUE(live->snapshotText().empty());

  SegEngineInfoSnapshot fetched;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error));
  EXPECT_GE(fetched.totalSegmentsCommitted, 2);
}

TEST_F(SegEngineFixture, TextSyntheticCommitsOnSentenceBoundary) {
  const std::string bufferId = makeLiveText();
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 200;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
  auto live = txt_get_live_entry(bufferId);
  ASSERT_TRUE(live);
  live->writePartial("Hi. There");
  EXPECT_EQ(live->segmentCount(), 1);
  EXPECT_EQ(live->snapshotText(), " There");
}

TEST_F(SegEngineFixture, SpeechEnergySilenceCommitsQuietAudio) {
  const std::string bufferId = makeLiveAudio();
  ASSERT_FALSE(bufferId.empty());
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  policy.minSegmentMs = 100;
  policy.maxSegmentMs = 10000;
  policy.silenceThresholdMs = 50;
  policy.hangoverMs = 0;
  policy.energyThresholdDb = 0.0;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error)) << error;
  EXPECT_FALSE(info.segmentBufferId.empty());

  std::vector<float> silence(1600, 0.0f);
  std::string appendCode;
  std::string appendError;
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, silence.data(), silence.size(), 16000, &appendCode,
                                        &appendError))
      << appendError;

  auto seg = seg_get_live_entry(info.segmentBufferId);
  ASSERT_TRUE(seg);
  const auto records = seg->snapshotWindow();
  ASSERT_EQ(records.size(), 1u);
  std::string reason;
  std::string source;
  int64_t createdAtMs = 0;
  int segmentIndex = -1;
  ASSERT_TRUE(seg_engine_peek_annotation(records[0].id, &reason, &source, &createdAtMs, &segmentIndex));
  EXPECT_EQ(reason, "energy_silence");
  EXPECT_EQ(source, "segmentation_engine");
}

TEST_F(SegEngineFixture, ContinuousFramesCheckpoint) {
  const std::string bufferId = makeLiveAudio();
  SegEnginePolicy policy;
  policy.evaluator = "continuous_frames";
  policy.checkpointIntervalMs = 100;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error)) << error;

  std::vector<float> samples(1600, 0.1f);
  std::string appendCode;
  std::string appendError;
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, samples.data(), samples.size(), 16000, &appendCode,
                                        &appendError))
      << appendError;

  auto seg = seg_get_live_entry(info.segmentBufferId);
  ASSERT_TRUE(seg);
  const auto records = seg->snapshotWindow();
  ASSERT_EQ(records.size(), 1u);
  std::string reason;
  ASSERT_TRUE(seg_engine_peek_annotation(records[0].id, &reason, nullptr, nullptr, nullptr));
  EXPECT_EQ(reason, "policy_checkpoint");
}

TEST_F(SegEngineFixture, OfflineTextSynthetic) {
  std::string bufferId;
  std::string err;
  ASSERT_TRUE(txt_create_offline_from_text("Hello. World", "", "", "", &bufferId, &err)) << err;
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 200;
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_segment_offline(bufferId, "text", policy, &segments, &outId, &count, &code,
                                         &error))
      << error;
  EXPECT_EQ(outId, bufferId);
  EXPECT_GE(count, 2);
  ASSERT_GE(segments.size(), 2u);
  EXPECT_EQ(segments[0].text, "Hello.");
  EXPECT_EQ(segments[0].reason, "punctuation");
}

TEST_F(SegEngineFixture, OfflineTextCutsALongSentenceByLength) {
  std::string bufferId;
  std::string err;
  // One sentence of 59 characters, its full stop only at the end.
  ASSERT_TRUE(txt_create_offline_from_text(
      "one two three four five six seven eight nine ten eleven twelve.", "", "", "",
      &bufferId, &err))
      << err;
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 20;
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_segment_offline(bufferId, "text", policy, &segments, &outId, &count, &code,
                                         &error))
      << error;
  ASSERT_GE(segments.size(), 3u);
  for (const auto &seg : segments) {
    EXPECT_LE(seg.endOffset - seg.startOffset, 20) << seg.text;
  }
  EXPECT_EQ(segments[0].reason, "length_limit");
}

// The speech segmenter reads samples as one mono stream: a multi-channel offline buffer
// would give wrong segment times, so it is refused (the caller decodes with forceMono).
TEST_F(SegEngineFixture, OfflineSpeechRejectsMultiChannelBuffer) {
  std::vector<float> stereo(48000 * 2, 0.0f);  // 1 s of two channels, interleaved
  std::string json;
  std::string err;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(stereo.data(), stereo.size(), 48000, 2, &json, &err,
                                             &errMsg))
      << errMsg;
  const auto idPos = json.find("off_");
  ASSERT_NE(idPos, std::string::npos) << json;
  const std::string bufferId = json.substr(idPos, json.find('"', idPos) - idPos);
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  EXPECT_FALSE(seg_engine_segment_offline(bufferId, "speech", policy, &segments, &outId, &count,
                                          &code, &error));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT") << error;
  EXPECT_NE(error.find("mono"), std::string::npos) << error;
}

TEST_F(SegEngineFixture, OfflineSpeechAcceptsMonoBuffer) {
  std::vector<float> mono(48000, 0.0f);
  std::string json;
  std::string err;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(mono.data(), mono.size(), 48000, 1, &json, &err,
                                             &errMsg))
      << errMsg;
  const auto idPos = json.find("off_");
  ASSERT_NE(idPos, std::string::npos) << json;
  const std::string bufferId = json.substr(idPos, json.find('"', idPos) - idPos);
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  EXPECT_TRUE(seg_engine_segment_offline(bufferId, "speech", policy, &segments, &outId, &count,
                                         &code, &error))
      << code << " " << error;
}

}  // namespace
