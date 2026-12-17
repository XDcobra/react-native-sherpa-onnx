/**
 * Host tests for shared SegmentRegistry / Seg* (no device required).
 *
 * Always-on: create/release, offline, live append/finalize, link-map CRUD.
 * Spool: always-on SEG2 smoke (temp files under fixture cache dir).
 *
 * Build: cmake -S test/cpp -B test/cpp/build && cmake --build test/cpp/build --target segmentbuffer_host_test
 */
#include "SegmentLinkMapRegistry.h"
#include "SegJson.h"
#include "SegmentRegistry.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <regex>
#include <string>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

class SegmentRegistryFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    cacheDir_ = fs::temp_directory_path() / ("seg_host_" + std::to_string(::getpid()));
    fs::create_directories(cacheDir_);
    seg_configure_cache_dir(cacheDir_.string());
  }

  void TearDown() override {
    seg_release_all_entries();
    slm_release_all_link_maps();
    std::error_code ec;
    fs::remove_all(cacheDir_, ec);
  }

  fs::path cacheDir_;
};

}  // namespace

TEST(SegmentJson, UnicodeEscapesAndRawPayload) {
  const auto records = segment_records_from_json(
      R"({"segments":[{"id":"caf\u00e9-\uD83D\uDE00","sourceAudioBufferId":"音声",)"
      R"("durationUs":9007199254740993,"payload":{"label":"caf\u00e9","nested":[{"id":"inner"}]}}]})");
  ASSERT_EQ(records.size(), 1u);
  EXPECT_EQ(records[0].id, "café-😀");
  EXPECT_EQ(records[0].kind, "speech");
  EXPECT_EQ(records[0].sourceAudioBufferId, "音声");
  EXPECT_EQ(records[0].durationUs, 9007199254740993LL);
  EXPECT_EQ(records[0].payloadJson, R"({"label":"caf\u00e9","nested":[{"id":"inner"}]})");
}

TEST(SegmentTime, SharedFramesToUsFixture) {
  std::ifstream fixture("test/fixtures/audiobuffer/frames-to-us.json");
  ASSERT_TRUE(fixture.is_open());
  const std::regex row(
      R"json(\s*\{ "frames": (\d+), "sampleRate": (-?\d+), "expectedUs": (\d+), "expectedFrame": (\d+) \},?\s*)json");
  size_t cases = 0;
  for (std::string line; std::getline(fixture, line);) {
    if (line == "[" || line == "]") continue;
    std::smatch match;
    ASSERT_TRUE(std::regex_match(line, match, row)) << line;
    const auto rate = std::stoi(match[2]);
    const auto us = std::stoll(match[3]);
    EXPECT_EQ(seg_frames_to_us(std::stoll(match[1]), rate), us) << line;
    EXPECT_EQ(so::UsToFrames(us, rate), std::stoll(match[4])) << line;
    ++cases;
  }
  EXPECT_GT(cases, 0u);
}

TEST(SegmentTime, CeilsMicrosecondsToFramesWithEdgeTolerance) {
  EXPECT_EQ(so::UsToFrames(32, 16000), 1);
  EXPECT_EQ(so::UsToFrames(62.5, 16000), 1);
  EXPECT_EQ(so::UsToFrames(62.50000000001, 16000), 1);
  EXPECT_EQ(so::UsToFrames(62.51, 16000), 2);
  EXPECT_EQ(so::UsToFrames(3000000.0 / 44100, 44100), 3);
  EXPECT_EQ(so::UsToFrames(-1, 16000), 0);
}

TEST(SegmentTime, RoundTripsAllFramesInASecondAtCommonRates) {
  for (int rate : {8000, 16000, 22050, 44100, 48000}) {
    for (int frame = 0; frame <= rate; ++frame) {
      ASSERT_EQ(so::UsToFrames(seg_frames_to_us(frame, rate), rate), frame) << rate;
    }
  }
}

TEST_F(SegmentRegistryFixture, CreateEmptyOffline_Release) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_empty_offline("", &id, &err)) << err;
  EXPECT_FALSE(id.empty());
  EXPECT_TRUE(seg_get_offline_entry(id) != nullptr);
  EXPECT_TRUE(seg_release_buffer(id));
  EXPECT_EQ(seg_get_offline_entry(id), nullptr);
}

TEST_F(SegmentRegistryFixture, ConcurrentCommitsAndReentrantAppendShareEventOrder) {
  std::string id, error;
  ASSERT_TRUE(seg_create_live("", 3, "off", "", true, 0, true, 0, &id, &error)) << error;
  auto entry = seg_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const auto append = [&](int sample, int expectedIndex) {
    int index = -1;
    std::string appendError;
    EXPECT_TRUE(seg_live_append_segment(id, "alignment", "", sample, sample + 1, 16000, 0,
                                        false, 0.0, "", nullptr, &index, &appendError))
        << appendError;
    EXPECT_EQ(index, expectedIndex);
  };

  std::promise<void> firstAtEmitter;
  std::promise<void> resumeFirst;
  auto firstWaiting = firstAtEmitter.get_future();
  auto resume = resumeFirst.get_future();
  std::mutex receivedMutex;
  std::vector<int> events;
  std::vector<int> totals;
  std::vector<int> callbacks;
  std::vector<int> samples;
  entry->setAppendedEmitter([&](const std::string &, const SegRecord &, int index, int total) {
    if (index == 0) {
      firstAtEmitter.set_value();
      resume.wait();
    }
    std::lock_guard<std::mutex> lock(receivedMutex);
    events.push_back(index);
    totals.push_back(total);
  });

  entry->addCommitListener([&](const std::string &, int index, const SegRecord &) {
    if (index == 0) append(40, 3);
  });
  entry->addCommitListener([&](const std::string &segmentId, int index, const SegRecord &record) {
    EXPECT_EQ(record.id, segmentId);
    std::lock_guard<std::mutex> lock(receivedMutex);
    callbacks.push_back(index);
    samples.push_back(record.startSample);
  });

  std::thread writer([&] { append(10, 0); });
  firstWaiting.wait();
  append(20, 1);
  append(30, 2);
  {
    std::lock_guard<std::mutex> lock(receivedMutex);
    EXPECT_TRUE(events.empty());
    EXPECT_TRUE(callbacks.empty());
  }
  resumeFirst.set_value();
  writer.join();

  EXPECT_EQ(events, (std::vector<int>{0, 1, 2, 3}));
  EXPECT_EQ(totals, (std::vector<int>{1, 2, 3, 3}));
  EXPECT_EQ(callbacks, events);
  EXPECT_EQ(samples, (std::vector<int>{10, 20, 30, 40}));
}

TEST_F(SegmentRegistryFixture, GeneratedIds_MatchTsDashedUuidPattern) {
  static const char *kPattern =
      "^(seg_off|seg_live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$";
  std::regex re(kPattern);
  for (int i = 0; i < 16; ++i) {
    std::string offId;
    std::string liveId;
    std::string err;
    ASSERT_TRUE(seg_create_empty_offline("", &offId, &err)) << err;
    ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &liveId, &err)) << err;
    EXPECT_TRUE(std::regex_match(offId, re)) << offId;
    EXPECT_TRUE(std::regex_match(liveId, re)) << liveId;
    EXPECT_TRUE(seg_release_buffer(offId));
    EXPECT_TRUE(seg_release_buffer(liveId));
  }
}

TEST_F(SegmentRegistryFixture, LiveAppendFinalize) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
  std::string segId;
  int segIndex = -1;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "audio_1", 0, 1600, 16000, 100, false, 0.0,
                                      "{\"source\":\"manual\"}", &segId, &segIndex, &err))
      << err;
  EXPECT_FALSE(segId.empty());
  EXPECT_GE(segIndex, 0);
  ASSERT_TRUE(seg_finalize_live(id, &err)) << err;
  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, LiveAppend_DurationInMicrosecondsFromSamples) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
  std::string segId;
  int segIndex = -1;
  // 16001 frames at 16 kHz = 1 000 062.5 µs (not a whole ms); 0 = derive from samples.
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "audio_1", 0, 16001, 16000, 0, false, 0.0,
                                      "{\"source\":\"manual\"}", &segId, &segIndex, &err))
      << err;
  auto live = seg_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  auto segs = live->snapshotWindow();
  ASSERT_EQ(segs.size(), 1u);
  EXPECT_EQ(segs[0].durationUs, 1000062);
  const std::string json = segment_records_to_json(segs);
  EXPECT_NE(json.find("\"durationUs\":1000062"), std::string::npos) << json;
  EXPECT_EQ(json.find("durationMs"), std::string::npos) << json;
  auto back = segment_records_from_json(json);
  ASSERT_EQ(back.size(), 1u);
  EXPECT_EQ(back[0].durationUs, 1000062);
  // An hour of audio in µs does not fit 32 bits.
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "audio_1", 16001, 16001 + 3600 * 16000,
                                      16000, 0, false, 0.0, "{\"source\":\"manual\"}", &segId,
                                      &segIndex, &err))
      << err;
  segs = live->snapshotWindow();
  ASSERT_EQ(segs.size(), 2u);
  EXPECT_EQ(segs[1].durationUs, int64_t{3600} * 1000000);
  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, InvalidId_FailsCleanly) {
  std::string err;
  EXPECT_FALSE(seg_finalize_live("seg_live_missing", &err));
}

TEST_F(SegmentRegistryFixture, LinkMap_CreateAddDuplicateReject) {
  std::string mapId;
  std::string err;
  ASSERT_TRUE(slm_create("", "", &mapId, &err)) << err;
  PaSegmentLink link;
  ASSERT_TRUE(slm_add_link(mapId, "t1", "s1", "alignment", false, 0.f, "", &link, &err)) << err;
  EXPECT_FALSE(link.linkId.empty());
  EXPECT_FALSE(slm_add_link(mapId, "t1", "s1", "alignment", false, 0.f, "", &link, &err));
  PaSegmentLinkMapInfo info;
  ASSERT_TRUE(slm_get_info(mapId, &info, &err)) << err;
  EXPECT_EQ(info.linkCount, 1);
  EXPECT_TRUE(slm_release(mapId));
}

TEST_F(SegmentRegistryFixture, LiveCursor_DrainOrderAndEmptySecond) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;

  for (int i = 0; i < 3; ++i) {
    std::string segId;
    int segIndex = -1;
    ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", i * 100, i * 100 + 50, 16000, 3, false,
                                        0.0, "{\"source\":\"manual\"}", &segId, &segIndex, &err))
        << err;
    EXPECT_EQ(segIndex, i);
  }

  int cursor = seg_live_create_cursor(id, &err);
  ASSERT_GE(cursor, 0) << err;

  int start = -1;
  auto batch1 = seg_live_drain_segments(id, cursor, 10, &start, &err);
  ASSERT_EQ(batch1.size(), 3u);
  EXPECT_EQ(start, 0);
  EXPECT_EQ(batch1[0].startSample, 0);
  EXPECT_EQ(batch1[1].startSample, 100);
  EXPECT_EQ(batch1[2].startSample, 200);

  start = -1;
  auto batch2 = seg_live_drain_segments(id, cursor, 10, &start, &err);
  EXPECT_TRUE(batch2.empty());
  EXPECT_EQ(start, -1);

  seg_live_release_cursor(id, cursor);
  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, LiveCursor_UnknownCursorReturnsEmpty) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
  std::string segId;
  int segIndex = -1;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", 0, 100, 16000, 6, false, 0.0,
                                      "{\"source\":\"manual\"}", &segId, &segIndex, &err))
      << err;

  int start = -1;
  auto batch = seg_live_drain_segments(id, /*unknown*/ 99999, 10, &start, &err);
  EXPECT_TRUE(batch.empty());
  EXPECT_EQ(start, -1);
  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, LiveCursor_EvictionPreservesAbsoluteStartIndex) {
  // C segment policy: eviction does not rewind cursors (unlike Text). Absolute startIndex
  // accounts for evictedCount so drained ids stay monotonic with written indices.
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", /*maxSegments*/ 2, "off", "", true, 0, false, 0, &id, &err))
      << err;

  int cursor = seg_live_create_cursor(id, &err);
  ASSERT_GE(cursor, 0) << err;

  for (int i = 0; i < 4; ++i) {
    std::string segId;
    int segIndex = -1;
    ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", i * 10, i * 10 + 5, 16000, 1, false, 0.0,
                                        "{\"source\":\"manual\"}", &segId, &segIndex, &err))
        << err;
    EXPECT_EQ(segIndex, i);
  }

  auto live = seg_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  {
    std::lock_guard<std::mutex> lock(live->lock);
    EXPECT_EQ(live->segments.size(), 2u);
    EXPECT_EQ(live->evictedCount, 2);
    EXPECT_EQ(live->totalSegmentsWritten, 4);
  }

  int start = -1;
  auto batch = seg_live_drain_segments(id, cursor, 10, &start, &err);
  // Cursor still at window pos 0; after two evictions window holds indices 2 and 3.
  ASSERT_EQ(batch.size(), 2u);
  EXPECT_EQ(start, 2);
  EXPECT_EQ(batch[0].startSample, 20);
  EXPECT_EQ(batch[1].startSample, 30);

  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, LiveFinalize_RejectsFurtherAppend) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
  ASSERT_TRUE(seg_finalize_live(id, &err)) << err;

  std::string segId;
  int segIndex = -1;
  EXPECT_FALSE(seg_live_append_segment(id, "speech", "a", 0, 100, 16000, 6, false, 0.0,
                                       "{\"source\":\"manual\"}", &segId, &segIndex, &err));
  EXPECT_NE(err.find("SEGMENT_ALREADY_FINALIZED"), std::string::npos);
  EXPECT_TRUE(seg_release_buffer(id));
}

// The create refuses an unknown spooling mode (one parser for both platforms), and the buffer
// API errors carry a SEGMENT_* code.
TEST_F(SegmentRegistryFixture, CreateRefusesUnknownSpoolModeAndOpsAreCoded) {
  std::string id;
  std::string err;
  EXPECT_FALSE(seg_create_live("", 100, "disk", "", true, 0, false, 0, &id, &err));
  EXPECT_EQ(err,
            "SEGMENT_INVALID_ARGUMENT: Invalid segment spooling mode: disk. Use 'off', 'auto', or "
            "'on'.");
  EXPECT_TRUE(id.empty());
  ASSERT_TRUE(seg_create_live("", 100, " Off ", "", true, 0, false, 0, &id, &err)) << err;
  ASSERT_TRUE(seg_finalize_live(id, &err)) << err;
  err.clear();
  EXPECT_FALSE(seg_finalize_live(id, &err));
  EXPECT_EQ(err.rfind("SEGMENT_ALREADY_FINALIZED: ", 0), 0u) << err;
  EXPECT_EQ(seg_live_input_state(id), 1);
  ASSERT_TRUE(seg_release_buffer(id));
  EXPECT_EQ(seg_live_input_state(id), -1);
  err.clear();
  EXPECT_FALSE(seg_finalize_live(id, &err));
  EXPECT_EQ(err, "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + id);
}

TEST_F(SegmentRegistryFixture, TmPageClamp) {
  EXPECT_EQ(seg_clamp_tm_page_count(-1), 0);
  EXPECT_EQ(seg_clamp_tm_page_count(0), 0);
  EXPECT_EQ(seg_clamp_tm_page_count(1), 1);
  EXPECT_EQ(seg_clamp_tm_page_count(SEG_TM_MAX_PAGE_COUNT), SEG_TM_MAX_PAGE_COUNT);
  EXPECT_EQ(seg_clamp_tm_page_count(SEG_TM_MAX_PAGE_COUNT + 1), SEG_TM_MAX_PAGE_COUNT);
  EXPECT_EQ(seg_clamp_tm_page_count(1'000'000), SEG_TM_MAX_PAGE_COUNT);
  EXPECT_EQ(SEG_TM_DEFAULT_PAGE_COUNT, SEG_TM_MAX_PAGE_COUNT);
}

TEST_F(SegmentRegistryFixture, OfflineFromLive_WindowSnapshotAndSlice) {
  std::string liveId;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &liveId, &err)) << err;
  for (int i = 0; i < 3; ++i) {
    std::string segId;
    int segIndex = -1;
    ASSERT_TRUE(seg_live_append_segment(liveId, "speech", "a", i * 100, i * 100 + 50, 16000, 3,
                                        false, 0.0, "{\"source\":\"manual\"}", &segId, &segIndex,
                                        &err))
        << err;
  }

  auto window = seg_live_get_window_segments(liveId, 1, 1);
  ASSERT_EQ(window.size(), 1u);
  EXPECT_EQ(window[0].startSample, 100);

  auto oob = seg_live_get_window_segments(liveId, 10, 5);
  EXPECT_TRUE(oob.empty());
  auto neg = seg_live_get_window_segments(liveId, -1, 5);
  EXPECT_TRUE(neg.empty());

  std::string offlineId;
  ASSERT_TRUE(seg_create_offline_from_live(liveId, "windowSnapshot", &offlineId, &err)) << err;
  EXPECT_EQ(seg_offline_segment_count(offlineId), 3);

  auto slice = seg_offline_get_segments(offlineId, 1, 2);
  ASSERT_EQ(slice.size(), 2u);
  EXPECT_EQ(slice[0].startSample, 100);
  EXPECT_EQ(slice[1].startSample, 200);

  EXPECT_TRUE(seg_release_buffer(liveId));
  EXPECT_TRUE(seg_release_buffer(offlineId));
}

TEST_F(SegmentRegistryFixture, OfflinePopulate_ThenSlice_SecondFails) {
  std::string offlineId;
  std::string err;
  ASSERT_TRUE(seg_create_empty_offline("audio_src", &offlineId, &err)) << err;
  EXPECT_EQ(seg_offline_segment_count(offlineId), 0);

  const auto emptySnapshot = seg_get_offline_entry(offlineId);
  ASSERT_NE(emptySnapshot, nullptr);
  SegRecord r;
  r.id = "seg_manual_1";
  r.kind = "speech";
  r.sourceAudioBufferId = "audio_src";
  r.startSample = 0;
  r.endSample = 1600;
  r.sampleRate = 16000;
  r.durationUs = 100000;
  ASSERT_TRUE(seg_offline_populate(offlineId, {r}, &err)) << err;
  EXPECT_EQ(seg_offline_segment_count(offlineId), 1);
  EXPECT_TRUE(emptySnapshot->segments.empty());
  EXPECT_FALSE(emptySnapshot->populated);
  const auto current = seg_get_offline_entry(offlineId);
  ASSERT_NE(current, nullptr);
  EXPECT_EQ(current->bufferId, offlineId);
  EXPECT_EQ(current->sourceAudioBufferId, "audio_src");
  EXPECT_TRUE(current->populated);

  auto slice = seg_offline_get_segments(offlineId, 0, 10);
  ASSERT_EQ(slice.size(), 1u);
  EXPECT_EQ(slice[0].id, "seg_manual_1");

  err.clear();
  EXPECT_FALSE(seg_offline_populate(offlineId, {r}, &err));
  EXPECT_NE(err.find("SEGMENT_INVALID_STATE"), std::string::npos);

  EXPECT_TRUE(seg_release_buffer(offlineId));
}

TEST_F(SegmentRegistryFixture, SpeechPayload_AcceptAndReject) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;

  std::string segId;
  int segIndex = -1;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", 0, 100, 16000, 6, false, 0.0,
                                      "{\"source\":\"manual\"}", &segId, &segIndex, &err))
      << err;
  ASSERT_TRUE(seg_live_append_segment(
      id, "speech", "a", 100, 200, 16000, 6, false, 0.0,
      "{\"source\":\"vad\",\"engine\":\"vad\",\"decision\":\"model\"}", &segId, &segIndex, &err))
      << err;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", 200, 300, 16000, 6, false, 0.0,
                                      "{\"source\":\"languageId\",\"lang\":\"en\"}", &segId,
                                      &segIndex, &err))
      << err;

  err.clear();
  EXPECT_FALSE(seg_live_append_segment(id, "speech", "a", 300, 400, 16000, 6, false, 0.0, "{}",
                                       &segId, &segIndex, &err));
  EXPECT_NE(err.find("SEGMENT_INVALID_ARGUMENT"), std::string::npos);

  err.clear();
  EXPECT_FALSE(seg_live_append_segment(id, "speech", "a", 300, 400, 16000, 6, false, 0.0,
                                       "{\"source\":\"nope\"}", &segId, &segIndex, &err));
  EXPECT_NE(err.find("SEGMENT_INVALID_ARGUMENT"), std::string::npos);

  err.clear();
  EXPECT_FALSE(seg_live_append_segment(id, "speech", "a", 300, 400, 16000, 6, false, 0.0,
                                       "{\"source\":\"manual\",\"extra\":1}", &segId, &segIndex,
                                       &err));
  EXPECT_NE(err.find("SEGMENT_INVALID_ARGUMENT"), std::string::npos);

  err.clear();
  EXPECT_FALSE(seg_live_append_segment(id, "speech", "a", 300, 400, 16000, 6, false, 0.0,
                                       "{\"source\":\"sid\"}", &segId, &segIndex, &err));
  EXPECT_NE(err.find("speakerName"), std::string::npos);

  EXPECT_TRUE(seg_release_buffer(id));
}

TEST_F(SegmentRegistryFixture, Spool_WriteFinalizeFullIfSpooled) {
  std::string id;
  std::string err;
  std::string spool = (cacheDir_ / "spool").string();
  ASSERT_TRUE(seg_create_live("", 100, "on", spool, true, 0, false, 0, &id, &err)) << err;
  std::string segId;
  int segIndex = -1;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "a", 0, 800, 16000, 50, false, 0.0,
                                      "{\"source\":\"manual\"}", &segId, &segIndex, &err))
      << err;
  ASSERT_TRUE(seg_finalize_live(id, &err)) << err;
  std::string offlineId;
  ASSERT_TRUE(seg_create_offline_from_live(id, "fullIfSpooled", &offlineId, &err)) << err;
  auto off = seg_get_offline_entry(offlineId);
  ASSERT_NE(off, nullptr);
  ASSERT_EQ(off->segments.size(), 1u);
  EXPECT_EQ(off->segments.front().id, segId);
}

TEST_F(SegmentRegistryFixture, WindowRemainsReadableWhileJournalWriteIsBlocked) {
  using namespace std::chrono_literals;
  std::string id, err;
  ASSERT_TRUE(seg_create_live("", 1, "on", "", true, 0, false, 0, &id, &err)) << err;
  auto entry = seg_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  auto append = [&](int start) {
    return seg_live_append_segment(id, "alignment", "", start, start + 1, 16000, 0,
                                   false, 0, "{}", nullptr, nullptr, &err);
  };
  ASSERT_TRUE(append(0)) << err;
  FILE *journal = entry->journalFile;
  ASSERT_NE(journal, nullptr);
  flockfile(journal);
  auto writer = std::async(std::launch::async, [&] { return append(1); });
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (entry->spoolLock.try_lock()) {
    entry->spoolLock.unlock();
    if (std::chrono::steady_clock::now() >= deadline) {
      ADD_FAILURE() << "writer never reserved the spool";
      break;
    }
    std::this_thread::yield();
  }
  auto reader = std::async(std::launch::async, [&] { return entry->snapshotWindow(); });
  EXPECT_EQ(reader.wait_for(2s), std::future_status::ready);
  EXPECT_EQ(writer.wait_for(0s), std::future_status::timeout);
  funlockfile(journal);
  ASSERT_TRUE(writer.get()) << err;
  const auto before = reader.get();
  ASSERT_EQ(before.size(), 1u);
  EXPECT_EQ(before[0].startSample, 0);
  const auto after = entry->snapshotWindow();
  ASSERT_EQ(after.size(), 1u);
  EXPECT_EQ(after[0].startSample, 1);
  EXPECT_EQ(entry->snapshotFullIfSpooled().size(), 2u);
}

TEST_F(SegmentRegistryFixture, AutoSpoolOpenFailureLeavesWindowAndCountsUnchanged) {
  std::string id;
  std::string err;
  const auto spool = cacheDir_ / "spool";
  fs::create_directory(spool.string() + ".segj");
  ASSERT_TRUE(seg_create_live("", 1, "auto", spool.string(), false, 1024, false, 0, &id, &err))
      << err;
  int commits = 0;
  ASSERT_GE(seg_live_add_commit_listener(
                id, [&](const std::string &, int, const SegRecord &) { ++commits; }, &err),
            0) << err;

  std::string firstId;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "", 0, 800, 16000, 50, false, 0.0,
                                      "{\"source\":\"manual\"}", &firstId, nullptr, &err))
      << err;
  const std::string largePayload =
      "{\"text\":\"" + std::string(1024, 'a') + "\"}";
  for (const auto &payload : {largePayload, std::string("{\"source\":\"manual\"}")}) {
    std::string rejectedId;
    int rejectedIndex = -1;
    EXPECT_FALSE(seg_live_append_segment(id, "alignment", "", 800, 1600, 16000, 50, false, 0.0,
                                         payload, &rejectedId, &rejectedIndex, &err));
    EXPECT_EQ(err.find("SEGMENT_SPOOL_WRITE_FAILED:"), 0u) << err;
    EXPECT_TRUE(rejectedId.empty());
    EXPECT_EQ(rejectedIndex, -1);
  }
  const auto entry = seg_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const auto window = entry->snapshotWindow();
  ASSERT_EQ(window.size(), 1u);
  EXPECT_EQ(window.front().id, firstId);
  EXPECT_EQ(entry->totalSegmentsWritten, 1);
  EXPECT_EQ(entry->evictedCount, 0);
  EXPECT_EQ(commits, 1);
}

TEST_F(SegmentRegistryFixture, AutoSpoolActivationRecordsTriggeringSegmentOnce) {
  std::string id;
  std::string err;
  const auto spool = (cacheDir_ / "spool").string();
  ASSERT_TRUE(seg_create_live("", 1, "auto", spool, true, 1024, false, 0, &id, &err))
      << err;
  std::string firstId;
  std::string secondId;
  ASSERT_TRUE(seg_live_append_segment(id, "speech", "", 0, 800, 16000, 50, false, 0.0,
                                      "{\"source\":\"manual\"}", &firstId, nullptr, &err))
      << err;
  const std::string largePayload =
      "{\"text\":\"" + std::string(1024, 'a') + "\"}";
  ASSERT_TRUE(seg_live_append_segment(id, "alignment", "", 800, 1600, 16000, 50, false, 0.0,
                                      largePayload, &secondId, nullptr, &err)) << err;
  ASSERT_TRUE(seg_finalize_live(id, &err)) << err;
  const auto entry = seg_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const auto records = entry->snapshotFullIfSpooled();
  ASSERT_EQ(records.size(), 2u);
  EXPECT_EQ(records[0].id, firstId);
  EXPECT_EQ(records[1].id, secondId);
}

namespace {
std::vector<std::string> g_emitted_kinds;
void CollectKind(const std::string &, const SegRecord &rec, int, int) {
  g_emitted_kinds.push_back(rec.kind);
}
}  // namespace

// The kind defaults to `speech` once, at the store: an append without a kind is stored and
// emitted (both hooks) as `speech`, so no platform defaults it.
TEST_F(SegmentRegistryFixture, AppendWithEmptyKindStoresAndEmitsSpeech) {
  std::string id;
  std::string err;
  ASSERT_TRUE(seg_create_live("", 100, "off", "", true, 0, true, 0, &id, &err)) << err;
  auto entry = seg_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  g_emitted_kinds.clear();
  entry->setAppendedEmitter([](const std::string &, const SegRecord &rec, int, int) {
    g_emitted_kinds.push_back(rec.kind);
  });
  seg_set_appended_emit_fn(&CollectKind);
  std::string segId;
  int segIndex = -1;
  const bool ok = seg_live_append_segment(id, "", "a", 0, 100, 16000, 6, false, 0.0,
                                          "{\"source\":\"manual\"}", &segId, &segIndex, &err);
  seg_set_appended_emit_fn(nullptr);
  ASSERT_TRUE(ok) << err;
  ASSERT_EQ(g_emitted_kinds.size(), 2u);
  EXPECT_EQ(g_emitted_kinds[0], "speech");
  EXPECT_EQ(g_emitted_kinds[1], "speech");
  ASSERT_EQ(entry->segments.size(), 1u);
  EXPECT_EQ(entry->segments[0].kind, "speech");
}
