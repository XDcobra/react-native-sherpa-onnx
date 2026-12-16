/**
 * Host tests for shared AudioRegistry / Pa* (no device required).
 *
 * Always-on: create/release, invalid IDs, offline RAM slice, live append/drain.
 * Opt-in mmap/spool: SHERPA_HOST_AUDIO_MMAP=1 ./audiobuffer_host_test
 *
 * Build: cmake -S test/cpp -B test/cpp/build && cmake --build test/cpp/build --target audiobuffer_host_test
 * Run:   ctest --test-dir test/cpp/build -R audiobuffer_host_test --output-on-failure
 */
#include "AudioRegistry.h"
#include "PaAdoptProducerAudio.h"
#include "PaResample.h"
#include "PaSaveRanges.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <mutex>
#include <new>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

TEST(AudioSaveRanges, SharedFrameSpansFixture) {
  std::ifstream fixture("test/fixtures/audiobuffer/save-ranges.txt");
  ASSERT_TRUE(fixture.is_open());
  int cases = 0;
  for (std::string line; std::getline(fixture, line);) {
    if (line.empty() || line.front() == '#') continue;
    std::istringstream row(line);
    std::string name;
    int rate;
    int64_t totalFrames;
    size_t rangeCount;
    ASSERT_TRUE(row >> name >> rate >> totalFrames >> rangeCount);
    SCOPED_TRACE(name);
    std::vector<PaUsRange> ranges(rangeCount);
    for (auto &range : ranges) ASSERT_TRUE(row >> range.fromUs >> range.toUs);
    const auto spans = pa_toFrameSpans(pa_normalizeUsRanges(ranges), rate, totalFrames);
    size_t spanCount;
    ASSERT_TRUE(row >> spanCount);
    ASSERT_EQ(spans.size(), spanCount);
    int64_t total = 0;
    for (const auto &span : spans) {
      int64_t start, end;
      ASSERT_TRUE(row >> start >> end);
      EXPECT_EQ(span.startFrame, start);
      EXPECT_EQ(span.endFrame, end);
      total += end - start;
    }
    EXPECT_EQ(pa_totalSaveFrames(spans), total);
    EXPECT_TRUE((row >> std::ws).eof());
    ++cases;
  }
  EXPECT_GT(cases, 0);
}

// Counts heap allocations of at least `g_big_alloc_bytes` while armed (0: off), so a test can
// assert that a large copy never builds a full heap duplicate of its source.
namespace {
std::atomic<size_t> g_big_alloc_bytes{0};
std::atomic<int> g_big_allocs{0};
}  // namespace

void *operator new(size_t size) {
  const size_t armed = g_big_alloc_bytes.load(std::memory_order_relaxed);
  if (armed != 0 && size >= armed) g_big_allocs.fetch_add(1, std::memory_order_relaxed);
  void *p = std::malloc(size ? size : 1);
  if (!p) throw std::bad_alloc();
  return p;
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }


namespace {

std::mutex g_seg_hook_mu;
std::atomic<int> g_seg_audio_append_n{0};
std::atomic<int> g_seg_finalized_n{0};
std::atomic<int> g_seg_released_n{0};
std::string g_seg_last_audio_id;
size_t g_seg_last_count = 0;
int g_seg_last_sr = 0;
int64_t g_seg_last_total = 0;

void ResetSegHooks() {
  std::lock_guard<std::mutex> lock(g_seg_hook_mu);
  g_seg_audio_append_n = 0;
  g_seg_finalized_n = 0;
  g_seg_released_n = 0;
  g_seg_last_audio_id.clear();
  g_seg_last_count = 0;
  g_seg_last_sr = 0;
  g_seg_last_total = 0;
}

class AudioRegistryFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    cacheDir_ = fs::temp_directory_path() / ("pa_host_" + std::to_string(::getpid()));
    fs::create_directories(cacheDir_);
    pa_configure_cache_dir(cacheDir_.string());
    pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(cacheDir_, ec);
  }

  fs::path cacheDir_;
};

}  // namespace

// Strong overrides of weak AudioRegistry stubs — assert C append/finalize/release notify.
void seg_engine_on_audio_append(const std::string &liveBufferId, const float * /*samples*/,
                                size_t count, int sampleRate, int64_t totalSamplesWritten) {
  std::lock_guard<std::mutex> lock(g_seg_hook_mu);
  g_seg_audio_append_n.fetch_add(1);
  g_seg_last_audio_id = liveBufferId;
  g_seg_last_count = count;
  g_seg_last_sr = sampleRate;
  g_seg_last_total = totalSamplesWritten;
}

void seg_engine_on_buffer_finalized(const std::string & /*bufferId*/) {
  g_seg_finalized_n.fetch_add(1);
}

void seg_engine_on_buffer_released(const std::string & /*bufferId*/) {
  g_seg_released_n.fetch_add(1);
}

TEST_F(AudioRegistryFixture, CreateEmptyOffline_AndRelease) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_empty_offline(16000, 1, &id, &errCode, &errMsg)) << errMsg;
  EXPECT_FALSE(id.empty());
  int sr = 0;
  int n = 0;
  ASSERT_TRUE(pa_get_offline_metadata(id, &sr, &n, &errCode, &errMsg));
  EXPECT_EQ(sr, 16000);
  EXPECT_EQ(n, 0);
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_FALSE(pa_get_offline_metadata(id, &sr, &n, &errCode, &errMsg));
}

TEST_F(AudioRegistryFixture, GeneratedIds_MatchTsDashedUuidPattern) {
  static const char *kPattern =
      "^(off|live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$";
  std::regex re(kPattern);
  for (int i = 0; i < 32; ++i) {
    std::string offId;
    std::string liveId;
    std::string errCode;
    std::string errMsg;
    ASSERT_TRUE(pa_create_empty_offline(16000, 1, &offId, &errCode, &errMsg)) << errMsg;
    ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &liveId, &errCode, &errMsg)) << errMsg;
    EXPECT_TRUE(std::regex_match(offId, re)) << offId;
    EXPECT_TRUE(std::regex_match(liveId, re)) << liveId;
    EXPECT_TRUE(pa_release_buffer(offId));
    EXPECT_TRUE(pa_release_buffer(liveId));
  }
}

TEST_F(AudioRegistryFixture, CreateOfflineFromSamples_ReadSlice) {
  std::vector<float> samples(1600, 0.25f);
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  ASSERT_NE(json.find("bufferId"), std::string::npos);

  auto pos = json.find("\"bufferId\":\"");
  ASSERT_NE(pos, std::string::npos);
  pos += 12;
  auto end = json.find('"', pos);
  std::string id = json.substr(pos, end - pos);

  std::vector<float> slice;
  ASSERT_TRUE(pa_get_offline_samples_slice(id, 0, 100, &slice, &errCode, &errMsg));
  ASSERT_EQ(slice.size(), 100u);
  EXPECT_FLOAT_EQ(slice[0], 0.25f);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, StereoOffline_DurationCountsFramesNotSamples) {
  // 1 s of 16 kHz stereo = 16000 frames = 32000 interleaved samples.
  std::vector<float> samples(32000, 0.1f);
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 2, &json,
                                             &errCode, &errMsg))
      << errMsg;
  EXPECT_NE(json.find("\"channelCount\":2"), std::string::npos) << json;
  EXPECT_NE(json.find("\"numSamples\":32000"), std::string::npos) << json;
  auto pos = json.find("\"durationUs\":");
  ASSERT_NE(pos, std::string::npos);
  // 16000 frames of 2 channels at 16 kHz, computed from the frames.
  EXPECT_EQ(std::stoll(json.substr(pos + 13)), 1000000) << json;
  EXPECT_EQ(json.find("durationMs"), std::string::npos) << json;
  pos = json.find("\"bufferId\":\"") + 12;
  EXPECT_TRUE(pa_release_buffer(json.substr(pos, json.find('"', pos) - pos)));
}

TEST_F(AudioRegistryFixture, LiveAppendDrainCursor) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  std::vector<float> chunk(320, 0.5f);
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
      << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  int cursor = live->createCursorHandle();
  auto drained = live->drainCursor(cursor, 320);
  EXPECT_EQ(drained.size(), 320u);
  live->releaseCursor(cursor);

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, AppendIntoFinalizedLive_AnswersNotRecording) {
  std::string id, offId, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));

  std::vector<float> chunk(320, 0.5f);
  errCode.clear();
  EXPECT_FALSE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_RECORDING");

  std::vector<int16_t> pcm(320, 100);
  errCode.clear();
  EXPECT_FALSE(
      pa_append_int16_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_RECORDING");

  std::string json;
  ASSERT_TRUE(pa_create_offline_from_samples(chunk.data(), chunk.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const size_t pos = json.find("\"bufferId\":\"") + 12;
  offId = json.substr(pos, json.find('"', pos) - pos);
  errCode.clear();
  EXPECT_FALSE(pa_append_offline_to_live(id, offId, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_RECORDING");

  EXPECT_TRUE(pa_release_buffer(offId));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, RefusedAppend_ReclassifiesAReleasedOrMovedBuffer) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  const std::runtime_error refused("Live buffer is not recording");

  // Still registered (a finalized buffer): not recording, with the entry's message.
  pa_set_refused_append_error(id, refused, &errCode, &errMsg);
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_RECORDING");
  EXPECT_EQ(errMsg, "Live buffer is not recording");

  // Released between the lookup and the append: not found, not "not recording".
  EXPECT_TRUE(pa_release_buffer(id));
  errCode.clear();
  pa_set_refused_append_error(id, refused, &errCode, &errMsg);
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");

  // Moved into an offline buffer: invalidated.
  std::string movedId, offlineId;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &movedId, &errCode, &errMsg)) << errMsg;
  std::vector<float> chunk(320, 0.5f);
  ASSERT_TRUE(pa_append_samples_to_live(movedId, chunk.data(), chunk.size(), 16000, &errCode,
                                        &errMsg))
      << errMsg;
  ASSERT_TRUE(pa_finalize_live(movedId, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(movedId, 0, &offlineId, &errCode, &errMsg))
      << errMsg;
  errCode.clear();
  pa_set_refused_append_error(movedId, refused, &errCode, &errMsg);
  EXPECT_EQ(errCode, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_TRUE(pa_release_buffer(offlineId));
}

TEST_F(AudioRegistryFixture, LiveCursorAtEnd_ReportsGoneNotAtEndAndFinishedAtEnd) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  std::vector<float> chunk(320, 0.5f);
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
      << errMsg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int cursor = live->createCursorHandle();
  ASSERT_GE(cursor, 0);

  // Recording: never at its end, even with everything drained.
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), 0);
  EXPECT_EQ(live->drainCursor(cursor, 320).size(), 320u);
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), 0);
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor + 99), -1);  // unknown cursor

  // Finished with unread samples: not at the end yet.
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), 0);

  // Finished and read to the end.
  EXPECT_EQ(live->drainCursor(cursor, 320).size(), 320u);
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), 1);

  // Released: gone, also for a finished recording that was read to its end.
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), -1);
  EXPECT_EQ(pa_live_cursor_at_end("no-such-buffer", 0), -1);
}

// A reader that holds the entry (the android drain pins it) outlives the id: a finished recording
// read to its end stays "at its end" after the release, every other state of a released id is gone.
TEST_F(AudioRegistryFixture, LiveEntryCursorAtEnd_FinishedReadToTheEndSurvivesTheRelease) {
  std::string errCode, errMsg;
  std::vector<float> chunk(320, 0.5f);
  float out[320];
  int copied = 0;

  // Finished and read to the end, then released.
  std::string id;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int cursor = live->createCursorHandle();
  ASSERT_TRUE(pa_drain_entry_cursor_into(live, cursor, out, 320, &copied, &errCode, &errMsg));
  EXPECT_EQ(copied, 320);
  EXPECT_EQ(pa_live_entry_cursor_at_end(live, id, cursor), 1);
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(pa_live_entry_cursor_at_end(live, id, cursor), 1);
  EXPECT_EQ(pa_live_cursor_at_end(id, cursor), -1);  // by id: gone

  // Finished with unread samples, released: the contract is invalidated.
  std::string id2;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id2, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_append_samples_to_live(id2, chunk.data(), chunk.size(), 16000, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(id2, &errCode, &errMsg));
  auto live2 = pa_get_live_entry(id2);
  const int cursor2 = live2->createCursorHandle();
  EXPECT_EQ(pa_live_entry_cursor_at_end(live2, id2, cursor2), 0);
  EXPECT_TRUE(pa_release_buffer(id2));
  EXPECT_EQ(pa_live_entry_cursor_at_end(live2, id2, cursor2), -1);

  // Still recording, released: gone too.
  std::string id3;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id3, &errCode, &errMsg)) << errMsg;
  auto live3 = pa_get_live_entry(id3);
  const int cursor3 = live3->createCursorHandle();
  EXPECT_EQ(pa_live_entry_cursor_at_end(live3, id3, cursor3), 0);
  EXPECT_TRUE(pa_release_buffer(id3));
  EXPECT_EQ(pa_live_entry_cursor_at_end(live3, id3, cursor3), -1);

  EXPECT_EQ(pa_live_entry_cursor_at_end(nullptr, "no-such-buffer", 0), -1);
}

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
TEST_F(AudioRegistryFixture, CopyLiveSamplesSlice_ParityWithSlice) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  std::vector<float> pcm(400);
  for (int i = 0; i < 400; ++i) {
    pcm[static_cast<size_t>(i)] = static_cast<float>(i) * 0.01f;
  }
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg))
      << errMsg;

  // Mid-slice parity
  {
    std::vector<float> viaGet;
    ASSERT_TRUE(pa_get_live_samples_slice(id, 50, 80, &viaGet, &errCode, &errMsg));
    ASSERT_EQ(viaGet.size(), 80u);

    std::vector<float> dest(80, -1.f);
    int copied = -1;
    ASSERT_TRUE(
        pa_copy_live_samples_slice(id, 50, 80, dest.data(), 80, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 80);
    for (size_t i = 0; i < viaGet.size(); ++i) {
      EXPECT_FLOAT_EQ(dest[i], viaGet[i]) << "i=" << i;
    }
  }

  // EOF clamp
  {
    std::vector<float> viaGet;
    ASSERT_TRUE(pa_get_live_samples_slice(id, 350, 100, &viaGet, &errCode, &errMsg));
    ASSERT_EQ(viaGet.size(), 50u);

    std::vector<float> dest(100, -1.f);
    int copied = -1;
    ASSERT_TRUE(
        pa_copy_live_samples_slice(id, 350, 100, dest.data(), 100, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 50);
    for (size_t i = 0; i < viaGet.size(); ++i) {
      EXPECT_FLOAT_EQ(dest[i], viaGet[i]);
    }
  }

  // Past end → zero copied
  {
    std::vector<float> dest(8, -1.f);
    int copied = -1;
    ASSERT_TRUE(
        pa_copy_live_samples_slice(id, 400, 8, dest.data(), 8, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 0);
    EXPECT_FLOAT_EQ(dest[0], -1.f);
  }

  // Invalid id
  {
    float scratch = 0.f;
    int copied = 99;
    errCode.clear();
    EXPECT_FALSE(
        pa_copy_live_samples_slice("live_missing", 0, 4, &scratch, 4, &copied, &errCode, &errMsg));
    EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
    EXPECT_EQ(copied, 0);
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, AppendInt16_ParityWithFloat) {
  std::string idFloat;
  std::string idInt16;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idFloat, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idInt16, &errCode, &errMsg)) << errMsg;

  const int16_t i16[] = {0, 32767, -32768, -1, 16384, -16384};
  const size_t n = sizeof(i16) / sizeof(i16[0]);
  std::vector<float> asFloat(n);
  for (size_t i = 0; i < n; ++i) {
    asFloat[i] = static_cast<float>(i16[i]) / 32768.0f;
  }

  ASSERT_TRUE(
      pa_append_samples_to_live(idFloat, asFloat.data(), asFloat.size(), 16000, &errCode, &errMsg))
      << errMsg;
  ASSERT_TRUE(
      pa_append_int16_samples_to_live(idInt16, i16, n, 16000, &errCode, &errMsg))
      << errMsg;

  auto liveF = pa_get_live_entry(idFloat);
  auto liveI = pa_get_live_entry(idInt16);
  ASSERT_NE(liveF, nullptr);
  ASSERT_NE(liveI, nullptr);
  EXPECT_EQ(liveF->totalSamplesWritten, liveI->totalSamplesWritten);
  EXPECT_EQ(liveF->totalSamplesWritten, static_cast<int64_t>(n));

  int cF = liveF->createCursorHandle();
  int cI = liveI->createCursorHandle();
  auto dF = liveF->drainCursor(cF, static_cast<int>(n));
  auto dI = liveI->drainCursor(cI, static_cast<int>(n));
  ASSERT_EQ(dF.size(), n);
  ASSERT_EQ(dI.size(), n);
  for (size_t i = 0; i < n; ++i) {
    EXPECT_FLOAT_EQ(dF[i], asFloat[i]) << "float path i=" << i;
    EXPECT_FLOAT_EQ(dI[i], asFloat[i]) << "int16 path i=" << i;
    EXPECT_FLOAT_EQ(dF[i], dI[i]) << "parity i=" << i;
  }
  liveF->releaseCursor(cF);
  liveI->releaseCursor(cI);

  // Invalid id
  errCode.clear();
  EXPECT_FALSE(pa_append_int16_samples_to_live("live_missing", i16, n, 16000, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");

  // Empty / null
  errCode.clear();
  EXPECT_FALSE(pa_append_int16_samples_to_live(idInt16, i16, 0, 16000, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_INVALID_ARGUMENT");

  ASSERT_TRUE(pa_finalize_live(idFloat, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(idInt16, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(idFloat));
  EXPECT_TRUE(pa_release_buffer(idInt16));
}

TEST_F(AudioRegistryFixture, AppendInt16_CountsOnlyTheCurrentProducer) {
  std::string id, errorCode, errorMessage;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errorCode, &errorMessage));
  const std::vector<int16_t> pcm(5000, 32767);
  size_t counts[2] = {};
  bool appended[2] = {};
  auto producer = [&](int i) {
    appended[i] = pa_append_int16_samples_to_live(id, pcm.data(), pcm.size(),
                                                i == 0 ? 16000 : 8000, nullptr, nullptr,
                                                &counts[i]);
  };
  std::thread first(producer, 0);
  std::thread second(producer, 1);
  first.join();
  second.join();

  EXPECT_TRUE(appended[0]);
  EXPECT_TRUE(appended[1]);
  EXPECT_EQ(counts[0], 5000u);
  EXPECT_EQ(counts[1], 10000u);
  EXPECT_EQ(pa_get_live_entry(id)->totalSamplesWritten.load(), 15000);
  ASSERT_TRUE(pa_finalize_live(id, &errorCode, &errorMessage));
  EXPECT_FALSE(pa_append_int16_samples_to_live(id, pcm.data(), pcm.size(), 16000,
                                             &errorCode, &errorMessage, &counts[0]));
  EXPECT_EQ(counts[0], 0u);
}

TEST_F(AudioRegistryFixture, AppendInt16_MultiChunkParityWithFloat) {
  // Forces portable int16 kChunk=4096 boundary (one full chunk + remainder).
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #4).
  constexpr size_t kN = 4096 + 257;
  std::string idFloat;
  std::string idInt16;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idFloat, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idInt16, &errCode, &errMsg)) << errMsg;

  std::vector<int16_t> i16(kN);
  std::vector<float> asFloat(kN);
  for (size_t i = 0; i < kN; ++i) {
    const int16_t v = static_cast<int16_t>((i % 60001) - 30000);
    i16[i] = v;
    asFloat[i] = static_cast<float>(v) / 32768.0f;
  }

  ASSERT_TRUE(
      pa_append_samples_to_live(idFloat, asFloat.data(), asFloat.size(), 16000, &errCode, &errMsg))
      << errMsg;
  ASSERT_TRUE(
      pa_append_int16_samples_to_live(idInt16, i16.data(), i16.size(), 16000, &errCode, &errMsg))
      << errMsg;

  auto liveF = pa_get_live_entry(idFloat);
  auto liveI = pa_get_live_entry(idInt16);
  ASSERT_NE(liveF, nullptr);
  ASSERT_NE(liveI, nullptr);
  EXPECT_EQ(liveF->totalSamplesWritten, liveI->totalSamplesWritten);
  EXPECT_EQ(liveF->totalSamplesWritten, static_cast<int64_t>(kN));

  int cF = liveF->createCursorHandle();
  int cI = liveI->createCursorHandle();
  auto dF = liveF->drainCursor(cF, static_cast<int>(kN));
  auto dI = liveI->drainCursor(cI, static_cast<int>(kN));
  liveF->releaseCursor(cF);
  liveI->releaseCursor(cI);
  ASSERT_EQ(dF.size(), kN);
  ASSERT_EQ(dI.size(), kN);
  for (size_t i = 0; i < kN; ++i) {
    EXPECT_FLOAT_EQ(dF[i], asFloat[i]) << "float path i=" << i;
    EXPECT_FLOAT_EQ(dI[i], asFloat[i]) << "int16 path i=" << i;
    EXPECT_FLOAT_EQ(dF[i], dI[i]) << "parity i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(idFloat, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(idInt16, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(idFloat));
  EXPECT_TRUE(pa_release_buffer(idInt16));
}

#if defined(__APPLE__)
TEST_F(AudioRegistryFixture, AppendInt16_VdspParityWithPortable) {
  // Portable vs Accelerate int16 path, including kChunk boundary.
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (D-I1).
  constexpr size_t kN = 4096 + 257;
  std::string idPortable;
  std::string idVdsp;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idPortable, &errCode, &errMsg))
      << errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &idVdsp, &errCode, &errMsg)) << errMsg;

  std::vector<int16_t> i16(kN);
  for (size_t i = 0; i < kN; ++i) {
    i16[i] = static_cast<int16_t>((i % 60001) - 30000);
  }

  ASSERT_TRUE(
      pa_append_int16_samples_to_live(idPortable, i16.data(), i16.size(), 16000, &errCode, &errMsg))
      << errMsg;
  ASSERT_TRUE(pa_append_int16_samples_to_live_vdsp(idVdsp, i16.data(), i16.size(), 16000, &errCode,
                                                   &errMsg))
      << errMsg;

  auto liveP = pa_get_live_entry(idPortable);
  auto liveV = pa_get_live_entry(idVdsp);
  ASSERT_NE(liveP, nullptr);
  ASSERT_NE(liveV, nullptr);
  EXPECT_EQ(liveP->totalSamplesWritten, liveV->totalSamplesWritten);
  EXPECT_EQ(liveP->totalSamplesWritten, static_cast<int64_t>(kN));

  int cP = liveP->createCursorHandle();
  int cV = liveV->createCursorHandle();
  auto dP = liveP->drainCursor(cP, static_cast<int>(kN));
  auto dV = liveV->drainCursor(cV, static_cast<int>(kN));
  liveP->releaseCursor(cP);
  liveV->releaseCursor(cV);
  ASSERT_EQ(dP.size(), kN);
  ASSERT_EQ(dV.size(), kN);
  for (size_t i = 0; i < kN; ++i) {
    EXPECT_FLOAT_EQ(dP[i], dV[i]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(idPortable, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(idVdsp, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(idPortable));
  EXPECT_TRUE(pa_release_buffer(idVdsp));
}
#endif

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
TEST_F(AudioRegistryFixture, DrainCursorInto_ParityWithAllocatingDrain) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  std::vector<float> pcm(640);
  for (int i = 0; i < 640; ++i) {
    pcm[static_cast<size_t>(i)] = static_cast<float>(i) * 0.001f;
  }
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg))
      << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);

  // Allocating drain mid-slice
  int cursorA = live->createCursorHandle();
  auto viaAlloc = live->drainCursor(cursorA, 200);
  ASSERT_EQ(viaAlloc.size(), 200u);

  // Into-dest drain from a fresh cursor for same range
  int cursorB = live->createCursorHandle();
  std::vector<float> dest(200, -1.f);
  int copied = -1;
  ASSERT_TRUE(pa_drain_cursor_into(id, cursorB, dest.data(), 200, &copied, &errCode, &errMsg))
      << errMsg;
  EXPECT_EQ(copied, 200);
  for (size_t i = 0; i < viaAlloc.size(); ++i) {
    EXPECT_FLOAT_EQ(dest[i], viaAlloc[i]) << "i=" << i;
  }

  // Remaining via into (EOF clamp)
  dest.assign(500, -1.f);
  ASSERT_TRUE(pa_drain_cursor_into(id, cursorB, dest.data(), 500, &copied, &errCode, &errMsg))
      << errMsg;
  EXPECT_EQ(copied, 440);
  auto viaAllocRest = live->drainCursor(cursorA, 500);
  ASSERT_EQ(viaAllocRest.size(), 440u);
  for (size_t i = 0; i < viaAllocRest.size(); ++i) {
    EXPECT_FLOAT_EQ(dest[i], viaAllocRest[i]) << "rest i=" << i;
  }

  // Empty drain
  ASSERT_TRUE(pa_drain_cursor_into(id, cursorB, dest.data(), 8, &copied, &errCode, &errMsg));
  EXPECT_EQ(copied, 0);

  // Invalid live id
  errCode.clear();
  copied = 99;
  EXPECT_FALSE(
      pa_drain_cursor_into("live_missing", 0, dest.data(), 8, &copied, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
  EXPECT_EQ(copied, 0);

  live->releaseCursor(cursorA);
  live->releaseCursor(cursorB);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, InvalidId_FailsCleanly) {
  std::vector<float> out;
  std::string errCode;
  std::string errMsg;
  EXPECT_FALSE(pa_get_offline_samples_slice("off_missing", 0, 10, &out, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
}

namespace {

std::string bufferIdFromCreateJson(const std::string &json) {
  auto pos = json.find("\"bufferId\":\"");
  if (pos == std::string::npos) return {};
  pos += 12;
  auto end = json.find('"', pos);
  if (end == std::string::npos) return {};
  return json.substr(pos, end - pos);
}

}  // namespace

// A stereo offline buffer is addressed in frames: `startFrame` / `frameCount` count
// interleaved L/R pairs, the result is `frames * channels` floats.
TEST_F(AudioRegistryFixture, CopyOfflineFrames_StereoCountsFrames) {
  constexpr int kFrames = 100;
  std::vector<float> samples(static_cast<size_t>(kFrames) * 2);
  for (int f = 0; f < kFrames; ++f) {
    samples[static_cast<size_t>(f) * 2] = static_cast<float>(f);          // L
    samples[static_cast<size_t>(f) * 2 + 1] = static_cast<float>(f) + 0.5f;  // R
  }
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 2, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string id = bufferIdFromCreateJson(json);
  ASSERT_FALSE(id.empty());

  int ch = 0;
  ASSERT_TRUE(pa_get_offline_channel_count(id, &ch, &errCode, &errMsg));
  EXPECT_EQ(ch, 2);

  // 10 frames from frame 10: 20 floats, the first pair is frame 10.
  std::vector<float> dest(20, -1.f);
  int64_t frames = -1;
  ASSERT_TRUE(pa_copy_offline_frames(id, 10, dest.data(), 20, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 10);
  EXPECT_FLOAT_EQ(dest[0], 10.f);
  EXPECT_FLOAT_EQ(dest[1], 10.5f);
  EXPECT_FLOAT_EQ(dest[18], 19.f);
  EXPECT_FLOAT_EQ(dest[19], 19.5f);

  // End clamp: 95 + 20 frames asked, 5 frames left.
  std::vector<float> big(40, -1.f);
  ASSERT_TRUE(pa_copy_offline_frames(id, 95, big.data(), 40, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 5);
  EXPECT_FLOAT_EQ(big[8], 99.f);
  EXPECT_FLOAT_EQ(big[9], 99.5f);
  EXPECT_FLOAT_EQ(big[10], -1.f);

  // Past the end, and room for less than one frame.
  ASSERT_TRUE(pa_copy_offline_frames(id, 100, big.data(), 40, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 0);
  ASSERT_TRUE(pa_copy_offline_frames(id, 0, big.data(), 1, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 0);

  EXPECT_TRUE(pa_release_buffer(id));
}

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
TEST_F(AudioRegistryFixture, CopyOfflineSamples_ParityWithSlice) {
  std::vector<float> samples(200);
  for (int i = 0; i < 200; ++i) {
    samples[static_cast<size_t>(i)] = static_cast<float>(i) * 0.01f;
  }
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string id = bufferIdFromCreateJson(json);
  ASSERT_FALSE(id.empty());

  // Mid-slice parity
  {
    std::vector<float> slice;
    ASSERT_TRUE(pa_get_offline_samples_slice(id, 50, 40, &slice, &errCode, &errMsg));
    ASSERT_EQ(slice.size(), 40u);

    std::vector<float> dest(40, -1.f);
    int copied = -1;
    ASSERT_TRUE(pa_copy_offline_samples(id, 50, dest.data(), 40, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 40);
    for (size_t i = 0; i < slice.size(); ++i) {
      EXPECT_FLOAT_EQ(dest[i], slice[i]) << "i=" << i;
    }
  }

  // EOF clamp
  {
    std::vector<float> dest(100, -1.f);
    int copied = -1;
    ASSERT_TRUE(pa_copy_offline_samples(id, 180, dest.data(), 100, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 20);
    std::vector<float> slice;
    ASSERT_TRUE(pa_get_offline_samples_slice(id, 180, 100, &slice, &errCode, &errMsg));
    ASSERT_EQ(slice.size(), 20u);
    for (size_t i = 0; i < slice.size(); ++i) {
      EXPECT_FLOAT_EQ(dest[i], slice[i]);
    }
  }

  // Past EOF → zero copied, success
  {
    std::vector<float> dest(8, -1.f);
    int copied = -1;
    ASSERT_TRUE(pa_copy_offline_samples(id, 200, dest.data(), 8, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 0);
    EXPECT_FLOAT_EQ(dest[0], -1.f);
  }

  // Empty / maxSamples 0
  {
    float scratch = 0.f;
    int copied = -1;
    ASSERT_TRUE(pa_copy_offline_samples(id, 0, &scratch, 0, &copied, &errCode, &errMsg));
    EXPECT_EQ(copied, 0);
  }

  // Invalid id
  {
    float scratch = 0.f;
    int copied = 99;
    errCode.clear();
    EXPECT_FALSE(
        pa_copy_offline_samples("off_missing", 0, &scratch, 4, &copied, &errCode, &errMsg));
    EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
    EXPECT_EQ(copied, 0);
  }

  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, CopyOfflineFramesCountsFramesOfAStereoBuffer) {
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::vector<float> samples(200);  // 100 stereo frames: L = 2f, R = 2f + 1
  for (int i = 0; i < 200; ++i) samples[static_cast<size_t>(i)] = static_cast<float>(i);
  std::string json, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 2, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string id = bufferIdFromCreateJson(json);
  ASSERT_FALSE(id.empty());
  std::vector<float> dest(50, -1.f);
  int64_t frames = -1;
  // Frame 10 on: 25 frames fit 50 floats.
  ASSERT_TRUE(pa_copy_offline_frames(id, 10, dest.data(), 50, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 25);
  EXPECT_FLOAT_EQ(dest[0], 20.f) << "frame 10 starts at float 20";
  EXPECT_FLOAT_EQ(dest[49], 69.f);
  // An odd room takes whole frames only.
  std::vector<float> odd(7, -1.f);
  ASSERT_TRUE(pa_copy_offline_frames(id, 0, odd.data(), 7, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 3);
  EXPECT_FLOAT_EQ(odd[5], 5.f);
  EXPECT_FLOAT_EQ(odd[6], -1.f) << "no half frame";
  // Near the end: 100 frames in the buffer, 95 on leaves 5.
  std::vector<float> big(100, -1.f);
  ASSERT_TRUE(pa_copy_offline_frames(id, 95, big.data(), 100, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 5);
  EXPECT_FLOAT_EQ(big[9], 199.f);
  EXPECT_FLOAT_EQ(big[10], -1.f);
  ASSERT_TRUE(pa_copy_offline_frames(id, 100, big.data(), 100, &frames, &errCode, &errMsg));
  EXPECT_EQ(frames, 0);
  EXPECT_FALSE(pa_copy_offline_frames("off_missing", 0, big.data(), 4, &frames, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
}

TEST_F(AudioRegistryFixture, OptInLargeMmap_SkippedWithoutEnv) {
  const char *flag = std::getenv("SHERPA_HOST_AUDIO_MMAP");
  if (flag == nullptr || std::string(flag) != "1") {
    GTEST_SKIP() << "Set SHERPA_HOST_AUDIO_MMAP=1 for large mmap opt-in test";
  }
  // ~2s of 48kHz float (~384k samples) — still modest; exercises threshold path when RAM low.
  const size_t n = 48000 * 2;
  std::vector<float> samples(n, 0.1f);
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 48000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
}

TEST_F(AudioRegistryFixture, AcquireOfflineSampleView_RamParityRangeAndRelease) {
  std::vector<float> samples(64);
  for (int i = 0; i < 64; ++i) {
    samples[static_cast<size_t>(i)] = static_cast<float>(i) * 0.5f;
  }
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string id = bufferIdFromCreateJson(json);
  ASSERT_FALSE(id.empty());

  std::vector<float> read;
  int readRate = 0;
  ASSERT_TRUE(pa_read_offline_samples(id, &read, &readRate));
  ASSERT_EQ(read.size(), samples.size());

  PaOfflineSampleView full;
  ASSERT_TRUE(pa_acquire_offline_sample_view(id, -1, -1, &full, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(full.sampleRate, readRate);
  EXPECT_EQ(full.count, read.size());
  ASSERT_NE(full.data, nullptr);
  ASSERT_TRUE(static_cast<bool>(full.entry));
  for (size_t i = 0; i < read.size(); ++i) {
    EXPECT_FLOAT_EQ(full.data[i], read[i]) << "i=" << i;
  }

  PaOfflineSampleView range;
  ASSERT_TRUE(pa_acquire_offline_sample_view(id, 10, 26, &range, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(range.count, 16u);
  ASSERT_NE(range.data, nullptr);
  for (size_t i = 0; i < range.count; ++i) {
    EXPECT_FLOAT_EQ(range.data[i], read[10 + i]);
  }

  // Past-end range clamps to empty success.
  PaOfflineSampleView past;
  ASSERT_TRUE(pa_acquire_offline_sample_view(id, 64, 80, &past, &errCode, &errMsg));
  EXPECT_EQ(past.count, 0u);
  EXPECT_EQ(past.data, nullptr);

  EXPECT_TRUE(pa_release_buffer(id));
  // Registry id is gone, but a held view keeps storage readable.
  EXPECT_FLOAT_EQ(full.data[0], read[0]);
  EXPECT_FLOAT_EQ(full.data[63], read[63]);
  PaOfflineSampleView missing;
  errCode.clear();
  EXPECT_FALSE(pa_acquire_offline_sample_view(id, -1, -1, &missing, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");
}

TEST_F(AudioRegistryFixture, AcquireOfflineSampleView_EmptyBuffer) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_empty_offline(16000, 1, &id, &errCode, &errMsg)) << errMsg;

  PaOfflineSampleView view;
  ASSERT_TRUE(pa_acquire_offline_sample_view(id, -1, -1, &view, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(view.count, 0u);
  EXPECT_EQ(view.sampleRate, 16000);
  EXPECT_EQ(view.data, nullptr);
  EXPECT_TRUE(static_cast<bool>(view.entry));

  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, SegEngineHooks_FireOnAppendFinalizeRelease) {
  ResetSegHooks();
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  std::vector<float> chunk(160, 0.25f);
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
      << errMsg;
  EXPECT_EQ(g_seg_audio_append_n.load(), 1);
  {
    std::lock_guard<std::mutex> lock(g_seg_hook_mu);
    EXPECT_EQ(g_seg_last_audio_id, id);
    EXPECT_EQ(g_seg_last_count, chunk.size());
    EXPECT_EQ(g_seg_last_sr, 16000);
    EXPECT_EQ(g_seg_last_total, static_cast<int64_t>(chunk.size()));
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(g_seg_finalized_n.load(), 1);

  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(g_seg_released_n.load(), 1);
}

namespace {

/** Append uneven chunks that wrap the ring; return golden linear stream. */
std::vector<float> appendUnevenWrapChunks(const std::string &id, int sampleRate,
                                          int64_t targetTotal, std::string *errCode,
                                          std::string *errMsg) {
  const int chunkSizes[] = {257, 320, 1600};
  std::vector<float> golden;
  golden.reserve(static_cast<size_t>(targetTotal));
  int chunkIdx = 0;
  int64_t seq = 0;
  while (static_cast<int64_t>(golden.size()) < targetTotal) {
    const int want = chunkSizes[chunkIdx % 3];
    ++chunkIdx;
    const int n =
        static_cast<int>(std::min<int64_t>(want, targetTotal - static_cast<int64_t>(golden.size())));
    std::vector<float> chunk(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      chunk[static_cast<size_t>(i)] = static_cast<float>(seq++) * 0.0001f;
    }
    EXPECT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), sampleRate, errCode, errMsg))
        << *errMsg;
    golden.insert(golden.end(), chunk.begin(), chunk.end());
  }
  return golden;
}

}  // namespace

TEST_F(AudioRegistryFixture, LiveRingWrap_AppendDrainMatchesGoldenTail) {
  // windowCapacity = max(sr, windowSec*sr) → 16000 even for sub-second windowSec.
  constexpr int kSr = 16000;
  constexpr double kWindowSec = 0.05;
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(kSr, 1, kWindowSec, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int cap = live->windowCapacity;
  ASSERT_EQ(cap, kSr);

  // Past one full ring plus uneven wrap; forces multi-span write + drain.
  const int64_t targetTotal = static_cast<int64_t>(cap) + 257 + 320 + 1600 + 400;
  const std::vector<float> golden =
      appendUnevenWrapChunks(id, kSr, targetTotal, &errCode, &errMsg);
  ASSERT_EQ(static_cast<int64_t>(golden.size()), targetTotal);
  EXPECT_EQ(live->totalSamplesWritten, targetTotal);
  EXPECT_EQ(live->totalSamplesDropped, targetTotal - cap);

  int cursor = live->createCursorHandle();
  auto drained = live->drainCursor(cursor, cap + 64);
  live->releaseCursor(cursor);
  ASSERT_EQ(drained.size(), static_cast<size_t>(cap));

  const float *tail = golden.data() + (golden.size() - static_cast<size_t>(cap));
  for (int i = 0; i < cap; ++i) {
    EXPECT_FLOAT_EQ(drained[static_cast<size_t>(i)], tail[i]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, LiveRingWrap_PeekVsDrainParity) {
  constexpr int kSr = 16000;
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(kSr, 1, 0.1, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int cap = live->windowCapacity;
  const int64_t targetTotal = static_cast<int64_t>(cap) + 900;
  (void)appendUnevenWrapChunks(id, kSr, targetTotal, &errCode, &errMsg);
  ASSERT_EQ(live->totalSamplesWritten, targetTotal);

  // Ring-relative mid window vs absolute drain of the same samples.
  constexpr int kPeekStart = 100;
  constexpr int kPeekCount = 480;

  std::vector<float> viaGet;
  ASSERT_TRUE(pa_get_live_samples_slice(id, kPeekStart, kPeekCount, &viaGet, &errCode, &errMsg));
  ASSERT_EQ(viaGet.size(), static_cast<size_t>(kPeekCount));

  std::vector<float> viaCopy(static_cast<size_t>(kPeekCount), -1.f);
  int copied = -1;
  ASSERT_TRUE(pa_copy_live_samples_slice(id, kPeekStart, kPeekCount, viaCopy.data(), kPeekCount,
                                         &copied, &errCode, &errMsg));
  EXPECT_EQ(copied, kPeekCount);

  int cursor = live->createCursorHandle();
  // Skip ring-relative prefix so drain lands on the same absolute range as peek.
  {
    std::vector<float> skip(static_cast<size_t>(kPeekStart));
    int skipCopied = -1;
    ASSERT_TRUE(pa_drain_cursor_into(id, cursor, skip.data(), kPeekStart, &skipCopied, &errCode,
                                     &errMsg));
    EXPECT_EQ(skipCopied, kPeekStart);
  }
  std::vector<float> viaDrain(static_cast<size_t>(kPeekCount), -2.f);
  ASSERT_TRUE(pa_drain_cursor_into(id, cursor, viaDrain.data(), kPeekCount, &copied, &errCode,
                                   &errMsg));
  EXPECT_EQ(copied, kPeekCount);
  live->releaseCursor(cursor);

  for (int i = 0; i < kPeekCount; ++i) {
    EXPECT_FLOAT_EQ(viaGet[static_cast<size_t>(i)], viaCopy[static_cast<size_t>(i)]) << "i=" << i;
    EXPECT_FLOAT_EQ(viaGet[static_cast<size_t>(i)], viaDrain[static_cast<size_t>(i)]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, LiveRingWrap_Int16ParityAndSegHook) {
  ResetSegHooks();
  constexpr int kSr = 16000;
  std::string idFloat;
  std::string idInt16;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(kSr, 1, 0.05, "", false, 0, &idFloat, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_create_live(kSr, 1, 0.05, "", false, 0, &idInt16, &errCode, &errMsg)) << errMsg;

  auto liveF = pa_get_live_entry(idFloat);
  auto liveI = pa_get_live_entry(idInt16);
  ASSERT_NE(liveF, nullptr);
  ASSERT_NE(liveI, nullptr);
  const int cap = liveF->windowCapacity;

  // Uneven int16 chunks past wrap; float twin built from the same convert.
  const int chunkSizes[] = {257, 320, 1600};
  int64_t seq = 0;
  int chunkIdx = 0;
  const int64_t targetTotal = static_cast<int64_t>(cap) + 500;
  int appendCalls = 0;
  while (liveF->totalSamplesWritten < targetTotal) {
    const int want = chunkSizes[chunkIdx % 3];
    ++chunkIdx;
    const int n = static_cast<int>(
        std::min<int64_t>(want, targetTotal - liveF->totalSamplesWritten));
    std::vector<int16_t> i16(static_cast<size_t>(n));
    std::vector<float> f32(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      // Deterministic non-trivial PCM spanning ±range.
      const int16_t v = static_cast<int16_t>(((seq + i) % 60001) - 30000);
      i16[static_cast<size_t>(i)] = v;
      f32[static_cast<size_t>(i)] = static_cast<float>(v) / 32768.0f;
    }
    seq += n;
    ASSERT_TRUE(pa_append_samples_to_live(idFloat, f32.data(), f32.size(), kSr, &errCode, &errMsg))
        << errMsg;
    ASSERT_TRUE(pa_append_int16_samples_to_live(idInt16, i16.data(), i16.size(), kSr, &errCode,
                                                &errMsg))
        << errMsg;
    ++appendCalls;
  }

  EXPECT_EQ(liveF->totalSamplesWritten, liveI->totalSamplesWritten);
  EXPECT_EQ(liveF->totalSamplesDropped, liveI->totalSamplesDropped);
  EXPECT_GE(liveF->totalSamplesDropped, 1);
  EXPECT_EQ(g_seg_audio_append_n.load(), appendCalls * 2);

  int cF = liveF->createCursorHandle();
  int cI = liveI->createCursorHandle();
  auto dF = liveF->drainCursor(cF, cap);
  auto dI = liveI->drainCursor(cI, cap);
  liveF->releaseCursor(cF);
  liveI->releaseCursor(cI);
  ASSERT_EQ(dF.size(), static_cast<size_t>(cap));
  ASSERT_EQ(dI.size(), static_cast<size_t>(cap));
  for (int i = 0; i < cap; ++i) {
    EXPECT_FLOAT_EQ(dF[static_cast<size_t>(i)], dI[static_cast<size_t>(i)]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(idFloat, &errCode, &errMsg));
  ASSERT_TRUE(pa_finalize_live(idInt16, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(idFloat));
  EXPECT_TRUE(pa_release_buffer(idInt16));
}

// Clone is one-copy; append offline→live uses floatPtr chunks.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
TEST_F(AudioRegistryFixture, CloneOffline_AndAppendOfflineToLive) {
  std::string errCode, errMsg, json;
  std::vector<float> pcm(1000);
  for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<float>(i) * 0.001f;
  ASSERT_TRUE(pa_create_offline_from_samples(pcm.data(), pcm.size(), 16000, 1, &json, &errCode,
                                             &errMsg))
      << errMsg;
  const std::string srcId = bufferIdFromCreateJson(json);
  ASSERT_FALSE(srcId.empty());

  std::string clonedId;
  ASSERT_TRUE(pa_clone_offline(srcId, &clonedId, &errCode, &errMsg)) << errMsg;
  auto src = pa_get_offline_entry(srcId);
  auto cloned = pa_get_offline_entry(clonedId);
  ASSERT_NE(src, nullptr);
  ASSERT_NE(cloned, nullptr);
  EXPECT_EQ(cloned->numSamples(), src->numSamples());
  EXPECT_EQ(cloned->sampleRate, src->sampleRate);
  ASSERT_NE(cloned->floatPtr(), nullptr);
  EXPECT_FLOAT_EQ(cloned->floatPtr()[10], pcm[10]);

  std::string liveId;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &liveId, &errCode, &errMsg)) << errMsg;
  ASSERT_TRUE(pa_append_offline_to_live(liveId, clonedId, &errCode, &errMsg)) << errMsg;
  auto live = pa_get_live_entry(liveId);
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->totalSamplesWritten, static_cast<int64_t>(pcm.size()));

  ASSERT_TRUE(pa_finalize_live(liveId, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(liveId));
  EXPECT_TRUE(pa_release_buffer(clonedId));
  EXPECT_TRUE(pa_release_buffer(srcId));
}

namespace {

std::string CreateOfflineForTest(const std::vector<float> &pcm, int sampleRate, int channels) {
  std::string json, errCode, errMsg;
  EXPECT_TRUE(pa_create_offline_from_samples(pcm.data(), pcm.size(), sampleRate, channels, &json,
                                             &errCode, &errMsg))
      << errMsg;
  return bufferIdFromCreateJson(json);
}

}  // namespace

// A large clone is written straight into its file: no heap copy of the whole source first.
TEST_F(AudioRegistryFixture, CloneOffline_LargeSourceNeverBuildsAFullHeapCopy) {
  pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);  // LOW → heap ~9 MiB
  const size_t n = (9ULL * 1024ULL * 1024ULL / sizeof(float)) + 2048;
  std::vector<float> samples(n);
  for (size_t i = 0; i < n; ++i) samples[i] = static_cast<float>(i % 97) * 0.001f;
  std::string json, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string srcId = bufferIdFromCreateJson(json);
  ASSERT_TRUE(pa_get_offline_entry(srcId)->isMmapBacked());
  samples = std::vector<float>();

  std::string cloneId;
  g_big_allocs = 0;
  g_big_alloc_bytes = 4ULL * 1024ULL * 1024ULL;
  const bool ok = pa_clone_offline(srcId, &cloneId, &errCode, &errMsg);
  g_big_alloc_bytes = 0;
  ASSERT_TRUE(ok) << errMsg;
  EXPECT_EQ(g_big_allocs.load(), 0) << "no heap allocation the size of the recording";

  auto src = pa_get_offline_entry(srcId);
  auto clone = pa_get_offline_entry(cloneId);
  ASSERT_NE(clone, nullptr);
  EXPECT_TRUE(clone->isMmapBacked());
  EXPECT_NE(clone->floatPtr(), src->floatPtr());
  ASSERT_EQ(clone->numSamples(), static_cast<int>(n));
  EXPECT_EQ(0, std::memcmp(clone->floatPtr(), src->floatPtr(), n * sizeof(float)));
  EXPECT_TRUE(pa_release_buffer(srcId));
  // The clone owns its file: it outlives the source.
  EXPECT_FLOAT_EQ(clone->floatPtr()[n - 1], static_cast<float>((n - 1) % 97) * 0.001f);
  EXPECT_TRUE(pa_release_buffer(cloneId));
}

// A large clone that cannot be written rejects; it does not fall back to a full heap copy.
TEST_F(AudioRegistryFixture, CloneOffline_LargeSourceRejectsWhenItsFileCannotBeWritten) {
  pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
  const size_t n = (9ULL * 1024ULL * 1024ULL / sizeof(float)) + 2048;
  std::vector<float> samples(n, 0.5f);
  std::string json, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string srcId = bufferIdFromCreateJson(json);
  ASSERT_TRUE(pa_get_offline_entry(srcId)->isMmapBacked());

  pa_configure_cache_dir("/nonexistent_pa_dir/none");
  std::string cloneId;
  EXPECT_FALSE(pa_clone_offline(srcId, &cloneId, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_FILE_WRITE_FAILED");
  EXPECT_TRUE(cloneId.empty());
  EXPECT_NE(pa_get_offline_entry(srcId), nullptr) << "the source is untouched";
  EXPECT_TRUE(pa_release_buffer(srcId));
}

// A producer (e.g. a denoiser) returns samples at its model rate. The caller's empty output buffer
// may carry another rate (the pipeline creates it at the input rate); adopt must label the data with
// the rate it was produced at, not leave a mislabelled buffer.
TEST_F(AudioRegistryFixture, Adopt_RelabelsWithProducerSampleRate) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_empty_offline(44100, 1, &id, &errCode, &errMsg)) << errMsg;
  std::vector<float> modelRate(16000, 0.25f);  // 1 s at 16 kHz
  ASSERT_TRUE(pa_adopt_offline_samples_if_empty(id, std::move(modelRate), &errCode, &errMsg, 16000))
      << errMsg;
  int sr = 0, n = 0;
  ASSERT_TRUE(pa_get_offline_metadata(id, &sr, &n, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(sr, 16000);
  EXPECT_EQ(n, 16000);
  auto entry = pa_get_offline_entry(id);
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->durationUs(), 1000000);
}

TEST_F(AudioRegistryFixture, DurationUsComesFromTheFramesNotMilliseconds) {
  // 12345 frames at 16 kHz = 771 562.5 us: floor, never a whole number of ms * 1000.
  std::vector<float> samples(12345, 0.1f);
  std::string json, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  auto pos = json.find("\"durationUs\":");
  ASSERT_NE(pos, std::string::npos) << json;
  EXPECT_EQ(std::stoll(json.substr(pos + 13)), 771562) << json;
  pos = json.find("\"bufferId\":\"") + 12;
  const std::string id = json.substr(pos, json.find('"', pos) - pos);
  auto entry = pa_get_offline_entry(id);
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->durationUs(), 771562);
  EXPECT_TRUE(pa_release_buffer(id));

  // A 3-hour live buffer at 48 kHz does not overflow 32 bits (10 800 000 000 us).
  std::string liveId;
  ASSERT_TRUE(pa_create_live(48000, 1, 2.0, "", false, 0, &liveId, &errCode, &errMsg)) << errMsg;
  auto live = pa_get_live_entry(liveId);
  ASSERT_TRUE(live);
  live->totalSamplesWritten = int64_t{48000} * 3 * 3600;
  live->state = PaLiveEntry::FINISHED;
  EXPECT_EQ(live->durationUs(), int64_t{10800000000});
  pa_release_buffer(liveId);
}

TEST_F(AudioRegistryFixture, Adopt_ZeroProducerRateKeepsBufferRate) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_empty_offline(22050, 1, &id, &errCode, &errMsg)) << errMsg;
  std::vector<float> s(22050, 0.1f);
  ASSERT_TRUE(pa_adopt_offline_samples_if_empty(id, std::move(s), &errCode, &errMsg)) << errMsg;
  int sr = 0, n = 0;
  ASSERT_TRUE(pa_get_offline_metadata(id, &sr, &n, &errCode, &errMsg)) << errMsg;
  EXPECT_EQ(sr, 22050);
}

// Offline separation: the engine resamples the mix to the model rate and returns every stem at that
// rate, mono-downmixed (`SeparationStemAudio`: samples + sampleRate). The caller's empty stem buffers
// may carry another rate (e.g. the mix rate); adopting each stem must label it with the stem's rate
// and leave the buffer mono.
TEST_F(AudioRegistryFixture, AdoptProducerAudio_SeparationStemsCarryModelRateAndStayMono) {
  struct StemAudio {  // same shape as sherpaonnx::SeparationStemAudio
    std::vector<float> samples;
    int32_t sampleRate = 0;
  };
  constexpr int kMixRate = 16000;
  constexpr int kModelRate = 44100;
  for (int stem = 0; stem < 2; ++stem) {
    std::string id, errCode, errMsg;
    ASSERT_TRUE(pa_create_empty_offline(kMixRate, 1, &id, &errCode, &errMsg)) << errMsg;
    StemAudio audio;
    audio.samples.assign(kModelRate, 0.2f);  // 1 s at the model rate
    audio.sampleRate = kModelRate;
    ASSERT_TRUE(pa_adopt_producer_audio_if_empty(id, audio, &errCode, &errMsg)) << errMsg;
    int sr = 0, n = 0, ch = 0;
    ASSERT_TRUE(pa_get_offline_metadata(id, &sr, &n, &errCode, &errMsg)) << errMsg;
    ASSERT_TRUE(pa_get_offline_channel_count(id, &ch, &errCode, &errMsg)) << errMsg;
    EXPECT_EQ(sr, kModelRate);
    EXPECT_EQ(ch, 1);
    EXPECT_EQ(n, kModelRate);
    auto entry = pa_get_offline_entry(id);
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->durationUs(), 1000000);
  }
}

// Live producers (separation, enhancement) append model-rate audio into a live buffer of the chunk
// rate. The append call must carry the producer's rate so the buffer resamples; passing the chunk
// rate instead stores model-rate samples unchanged (2.76x too long here).
TEST_F(AudioRegistryFixture, LiveAppend_ProducerRateResamplesToBufferRate) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 10.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  std::vector<float> modelRate(44100, 0.3f);  // 1 s at 44.1 kHz
  ASSERT_TRUE(pa_append_samples_to_live(id, modelRate.data(), modelRate.size(), 44100, &errCode,
                                        &errMsg))
      << errMsg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->totalSamplesWritten, 16000);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, Difference_SubtractsPartAndPadsTheShorterOne) {
  const std::string mixId = CreateOfflineForTest({0.5f, 0.25f, -0.5f, 1.0f, 0.75f}, 16000, 1);
  const std::string partId = CreateOfflineForTest({0.25f, 0.25f, 0.5f}, 16000, 1);

  std::string outId, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_difference(mixId, partId, 1.0f, &outId, &errCode, &errMsg))
      << errMsg;
  auto out = pa_get_offline_entry(outId);
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(out->sampleRate, 16000);
  EXPECT_EQ(out->channelCount, 1);
  ASSERT_EQ(out->numSamples(), 5);
  const float *p = out->floatPtr();
  EXPECT_FLOAT_EQ(p[0], 0.25f);
  EXPECT_FLOAT_EQ(p[1], 0.0f);
  EXPECT_FLOAT_EQ(p[2], -1.0f);
  EXPECT_FLOAT_EQ(p[3], 1.0f);  // part padded with silence
  EXPECT_FLOAT_EQ(p[4], 0.75f);

  // Longer part: the mix counts as silence past its end; gain scales the part.
  std::string swappedId;
  ASSERT_TRUE(
      pa_create_offline_from_difference(partId, mixId, 0.5f, &swappedId, &errCode, &errMsg))
      << errMsg;
  auto swapped = pa_get_offline_entry(swappedId);
  ASSERT_NE(swapped, nullptr);
  ASSERT_EQ(swapped->numSamples(), 5);
  EXPECT_FLOAT_EQ(swapped->floatPtr()[0], 0.0f);
  EXPECT_FLOAT_EQ(swapped->floatPtr()[2], 0.75f);
  EXPECT_FLOAT_EQ(swapped->floatPtr()[3], -0.5f);
  EXPECT_FLOAT_EQ(swapped->floatPtr()[4], -0.375f);

  // Sources stay valid and unchanged.
  ASSERT_NE(pa_get_offline_entry(mixId), nullptr);
  EXPECT_FLOAT_EQ(pa_get_offline_entry(mixId)->floatPtr()[0], 0.5f);

  EXPECT_TRUE(pa_release_buffer(outId));
  EXPECT_TRUE(pa_release_buffer(swappedId));
  EXPECT_TRUE(pa_release_buffer(mixId));
  EXPECT_TRUE(pa_release_buffer(partId));
}

TEST_F(AudioRegistryFixture, Difference_OfSameBufferIsSilence) {
  const std::string id = CreateOfflineForTest({0.1f, -0.2f, 0.3f}, 22050, 1);
  std::string outId, errCode, errMsg;
  ASSERT_TRUE(pa_create_offline_from_difference(id, id, 1.0f, &outId, &errCode, &errMsg))
      << errMsg;
  auto out = pa_get_offline_entry(outId);
  ASSERT_NE(out, nullptr);
  ASSERT_EQ(out->numSamples(), 3);
  for (int i = 0; i < 3; ++i) EXPECT_FLOAT_EQ(out->floatPtr()[i], 0.0f);
  EXPECT_TRUE(pa_release_buffer(outId));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AudioRegistryFixture, Difference_EmptyPartCopiesMix) {
  std::string emptyId, errCode, errMsg;
  ASSERT_TRUE(pa_create_empty_offline(16000, 1, &emptyId, &errCode, &errMsg)) << errMsg;
  const std::string mixId = CreateOfflineForTest({0.1f, 0.2f}, 16000, 1);
  std::string outId;
  ASSERT_TRUE(pa_create_offline_from_difference(mixId, emptyId, 1.0f, &outId, &errCode, &errMsg))
      << errMsg;
  auto out = pa_get_offline_entry(outId);
  ASSERT_NE(out, nullptr);
  ASSERT_EQ(out->numSamples(), 2);
  EXPECT_FLOAT_EQ(out->floatPtr()[1], 0.2f);
  EXPECT_TRUE(pa_release_buffer(outId));
  EXPECT_TRUE(pa_release_buffer(mixId));
  EXPECT_TRUE(pa_release_buffer(emptyId));
}

TEST_F(AudioRegistryFixture, Difference_RejectsMismatchesAndUnknownIds) {
  const std::string mono16k = CreateOfflineForTest({0.1f, 0.2f}, 16000, 1);
  const std::string mono48k = CreateOfflineForTest({0.1f, 0.2f}, 48000, 1);
  const std::string stereo16k = CreateOfflineForTest({0.1f, 0.2f, 0.3f, 0.4f}, 16000, 2);
  std::string outId, errCode, errMsg;

  EXPECT_FALSE(
      pa_create_offline_from_difference(mono16k, mono48k, 1.0f, &outId, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_SAMPLE_RATE_MISMATCH");

  EXPECT_FALSE(
      pa_create_offline_from_difference(mono16k, stereo16k, 1.0f, &outId, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_CHANNEL_COUNT_MISMATCH");

  EXPECT_FALSE(pa_create_offline_from_difference(mono16k, "off_missing", 1.0f, &outId, &errCode,
                                                 &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_NOT_FOUND");

  EXPECT_FALSE(pa_create_offline_from_difference(mono16k, mono16k, std::nanf(""), &outId,
                                                 &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_INVALID_ARGUMENT");
  EXPECT_TRUE(outId.empty());

  EXPECT_TRUE(pa_release_buffer(mono16k));
  EXPECT_TRUE(pa_release_buffer(mono48k));
  EXPECT_TRUE(pa_release_buffer(stereo16k));
}

// Listener may remove itself during notify without deadlocking on listener mutex.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #13).
TEST_F(AudioRegistryFixture, AppendListener_SelfRemoveDuringNotify) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);

  std::atomic<int> fires{0};
  int token = -1;
  token = live->addAppendListener([&]() {
    fires.fetch_add(1);
    live->removeAppendListener(token);
  });
  EXPECT_EQ(live->appendListenerCount(), 1u);

  std::vector<float> chunk(80, 0.1f);
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
      << errMsg;
  EXPECT_EQ(fires.load(), 1);
  EXPECT_EQ(live->appendListenerCount(), 0u);

  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
      << errMsg;
  EXPECT_EQ(fires.load(), 1);

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

// Heap mmap when payload exceeds RAM-class threshold; small stays RAM.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — mmap threshold).
TEST_F(AudioRegistryFixture, CreateOffline_ForcesMmapWhenOverLowThreshold) {
  pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);  // LOW → heap ~9 MiB

  {
    std::vector<float> small(1024);
    for (size_t i = 0; i < small.size(); ++i) {
      small[i] = static_cast<float>(i % 17) * 0.01f;
    }
    std::string json;
    std::string errCode;
    std::string errMsg;
    ASSERT_TRUE(pa_create_offline_from_samples(small.data(), small.size(), 16000, 1, &json,
                                               &errCode, &errMsg))
        << errMsg;
    const std::string id = bufferIdFromCreateJson(json);
    ASSERT_FALSE(id.empty());
    auto entry = pa_get_offline_entry(id);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->storageKind(), "ram");
    EXPECT_EQ(entry->numSamples(), static_cast<int>(small.size()));
    EXPECT_TRUE(pa_release_buffer(id));
  }

  // LOW heap threshold ≈ 9 MiB → need > 9 MiB / 4 bytes samples.
  const size_t n = (9ULL * 1024ULL * 1024ULL / sizeof(float)) + 2048;
  std::vector<float> samples(n);
  for (size_t i = 0; i < n; ++i) {
    samples[i] = static_cast<float>(i % 97) * 0.001f;
  }
  std::string json;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000, 1, &json,
                                             &errCode, &errMsg))
      << errMsg;
  const std::string id = bufferIdFromCreateJson(json);
  ASSERT_FALSE(id.empty());
  auto entry = pa_get_offline_entry(id);
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->storageKind(), "mmap");
  EXPECT_TRUE(entry->isMmapBacked());
  EXPECT_EQ(entry->numSamples(), static_cast<int>(n));
  const float *ptr = entry->floatPtr();
  ASSERT_NE(ptr, nullptr);
  EXPECT_FLOAT_EQ(ptr[0], samples[0]);
  EXPECT_FLOAT_EQ(ptr[n / 2], samples[n / 2]);
  EXPECT_FLOAT_EQ(ptr[n - 1], samples[n - 1]);
  EXPECT_TRUE(pa_release_buffer(id));
}

// A release while another holder still uses a live entry leaves the storage to that
// holder; when it lets go, the temporary spool is deleted.
TEST_F(AudioRegistryFixture, LiveReleaseWithOtherHolderFreesSpoolWithLastHolder) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;
  const std::string spoolPath = (cacheDir_ / "live_release_last_holder.wav").string();
  {
    auto holder = pa_get_live_entry(id);
    ASSERT_NE(holder, nullptr);
    holder->enableSpool(spoolPath, /*temporary=*/true);
    ASSERT_TRUE(holder->hasActiveSpool);
    std::vector<float> chunk(320, 0.25f);
    ASSERT_TRUE(
        pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
        << errMsg;

    EXPECT_TRUE(pa_release_buffer(id));
    EXPECT_EQ(pa_get_live_entry(id), nullptr);
    // The holder still reads it: storage stays.
    EXPECT_TRUE(fs::exists(spoolPath));
  }
  EXPECT_FALSE(fs::exists(spoolPath));
}

// Orchestration spools are written to resolveAppBaseDir('tmp'), which is the "tmp"
// subfolder of the cache dir on Android; the startup sweep must find them there too.
TEST_F(AudioRegistryFixture, OrchestrationSweepCoversTmpSubfolder) {
  const fs::path tmpDir = cacheDir_ / "tmp";
  fs::create_directories(tmpDir);
  const fs::path inTmp = tmpDir / "orch_session_acc.wav";
  const fs::path inRoot = cacheDir_ / "orch_session2_acc.wav";
  const fs::path other = tmpDir / "keep_me.wav";
  const fs::path fresh = tmpDir / "orch_fresh_acc.wav";
  for (const auto &p : {inTmp, inRoot, other}) {
    std::ofstream(p) << "x";
    fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(2));
  }
  std::ofstream(fresh) << "x";
  pa_cleanupOrphanedOrchestrationFiles(60);
  EXPECT_FALSE(fs::exists(inTmp));
  EXPECT_FALSE(fs::exists(inRoot));
  EXPECT_TRUE(fs::exists(other));
  EXPECT_TRUE(fs::exists(fresh));
}

// Spool keeps full history behind a tiny ring window.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — live spool).
TEST_F(AudioRegistryFixture, LiveSpool_BehindRingDrainMatchesFullHistory) {
  const std::string spoolPath = (cacheDir_ / "live_spool_lossless.wav").string();
  std::string id;
  std::string errCode;
  std::string errMsg;
  // windowCapacity = max(sr, windowSec*sr) → at least 1 s @ 16 kHz = 16000
  ASSERT_TRUE(pa_create_live(16000, 1, 0.05, spoolPath, false, 0, &id, &errCode, &errMsg))
      << errMsg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  ASSERT_TRUE(live->hasActiveSpool);
  const int cap = live->windowCapacity;
  ASSERT_GE(cap, 16000);

  std::vector<float> golden;
  golden.reserve(static_cast<size_t>(cap) * 2 + 1024);
  // Uneven chunks totaling > 2× ring so drain must read spool behind the ring.
  while (static_cast<int>(golden.size()) < cap * 2 + 513) {
    const int c = 257 + static_cast<int>(golden.size() % 64);
    std::vector<float> chunk(static_cast<size_t>(c));
    for (int i = 0; i < c; ++i) {
      chunk[static_cast<size_t>(i)] =
          static_cast<float>(golden.size() + static_cast<size_t>(i)) * 0.001f;
    }
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
        << errMsg;
    golden.insert(golden.end(), chunk.begin(), chunk.end());
  }
  ASSERT_GT(static_cast<int>(golden.size()), cap);

  int cursor = live->createCursorHandle();
  std::vector<float> drained;
  drained.reserve(golden.size());
  std::vector<float> buf(512);
  for (;;) {
    int copied = 0;
    ASSERT_TRUE(pa_drain_cursor_into(id, cursor, buf.data(), static_cast<int>(buf.size()), &copied,
                                     &errCode, &errMsg))
        << errMsg;
    if (copied <= 0) break;
    drained.insert(drained.end(), buf.begin(), buf.begin() + copied);
  }
  live->releaseCursor(cursor);

  ASSERT_EQ(drained.size(), golden.size());
  for (size_t i = 0; i < golden.size(); ++i) {
    EXPECT_FLOAT_EQ(drained[i], golden[i]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

// fullIfSpooled transfer adopts spool via mmap when over file-origin threshold.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #9 / B — transfer mmap).
TEST_F(AudioRegistryFixture, TransferOfflineFromLive_FullIfSpooledIsMmap) {
  pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);  // LOW → file ~6 MiB
  const std::string spoolPath = (cacheDir_ / "live_spool_transfer.wav").string();
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 0.1, spoolPath, false, 0, &id, &errCode, &errMsg)) << errMsg;

  // File-origin threshold ≈ 6 MiB → payload must exceed that (WAV header + floats).
  const size_t n = (6ULL * 1024ULL * 1024ULL / sizeof(float)) + 4096;
  std::vector<float> golden(n);
  for (size_t i = 0; i < n; ++i) {
    golden[i] = static_cast<float>(i % 53) * 0.002f;
  }
  const size_t chunk = 16000;
  for (size_t off = 0; off < n; off += chunk) {
    const size_t m = std::min(chunk, n - off);
    ASSERT_TRUE(pa_append_samples_to_live(id, golden.data() + off, m, 16000, &errCode, &errMsg))
        << errMsg;
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg)) << errMsg;
  std::string offlineId;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &offlineId, &errCode, &errMsg)) << errMsg;
  ASSERT_FALSE(offlineId.empty());

  auto offline = pa_get_offline_entry(offlineId);
  ASSERT_NE(offline, nullptr);
  EXPECT_EQ(offline->storageKind(), "mmap");
  EXPECT_TRUE(offline->isMmapBacked());
  EXPECT_EQ(offline->numSamples(), static_cast<int>(n));
  const float *ptr = offline->floatPtr();
  ASSERT_NE(ptr, nullptr);
  EXPECT_FLOAT_EQ(ptr[0], golden[0]);
  EXPECT_FLOAT_EQ(ptr[n / 2], golden[n / 2]);
  EXPECT_FLOAT_EQ(ptr[n - 1], golden[n - 1]);

  // Live id invalidated after transfer.
  errCode.clear();
  std::vector<float> one(1, 0.f);
  EXPECT_FALSE(pa_append_samples_to_live(id, one.data(), one.size(), 16000, &errCode, &errMsg));
  EXPECT_EQ(errCode, "AUDIO_BUFFER_INVALIDATED");

  EXPECT_TRUE(pa_release_buffer(offlineId));
}

// Min-interval coalesces JS append callbacks; flush emits the rest.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — append-event coalesce).
TEST_F(AudioRegistryFixture, AppendEvents_MinIntervalCoalescesCallbacks) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", true, 50, &id, &errCode, &errMsg)) << errMsg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);

  std::atomic<int> calls{0};
  std::atomic<int> frames{0};
  live->onFramesAppended = [&](const PaLiveFramesAppendedPayload &p) {
    calls.fetch_add(1);
    frames.fetch_add(p.frameCount);
  };

  std::vector<float> chunk(100, 0.25f);
  constexpr int kBurst = 10;
  for (int i = 0; i < kBurst; ++i) {
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &errCode, &errMsg))
        << errMsg;
  }
  // First append emits immediately (lastAppendEventAtMs==0); rest stay pending inside interval.
  EXPECT_EQ(calls.load(), 1);
  EXPECT_EQ(frames.load(), 100);

  live->flushPendingFramesAppended();
  EXPECT_EQ(calls.load(), 2);
  EXPECT_EQ(frames.load(), kBurst * 100);

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

// Matched SR must not drift; mismatched SR resamples length ≈ n * out/in.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
TEST_F(AudioRegistryFixture, Append_MatchedSampleRate_NoResampleDrift) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  std::vector<float> pcm(500);
  for (int i = 0; i < 500; ++i) {
    pcm[static_cast<size_t>(i)] = static_cast<float>(i) * 0.01f;
  }
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg))
      << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  int cursor = live->createCursorHandle();
  auto drained = live->drainCursor(cursor, static_cast<int>(pcm.size()));
  live->releaseCursor(cursor);
  ASSERT_EQ(drained.size(), pcm.size());
  for (size_t i = 0; i < pcm.size(); ++i) {
    EXPECT_FLOAT_EQ(drained[i], pcm[i]) << "i=" << i;
  }

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
TEST_F(AudioRegistryFixture, Append_MismatchedSampleRate_ResamplesLength) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  const size_t nIn = 4800;  // 100 ms @ 48 kHz
  std::vector<float> pcm(nIn, 0.5f);
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 48000, &errCode, &errMsg))
      << errMsg;

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int64_t expected = static_cast<int64_t>(nIn) * 16000 / 48000;
  EXPECT_NEAR(static_cast<double>(live->totalSamplesWritten), static_cast<double>(expected), 1.0);

  int cursor = live->createCursorHandle();
  auto drained = live->drainCursor(cursor, static_cast<int>(expected) + 8);
  live->releaseCursor(cursor);
  EXPECT_NEAR(static_cast<double>(drained.size()), static_cast<double>(expected), 1.0);

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

// Resolve under g_pa_mutex then append/drain outside — concurrent lookup must not hang.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #11).
TEST_F(AudioRegistryFixture, Append_ConcurrentWithLookup_NoDeadlock) {
  std::string id;
  std::string errCode;
  std::string errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &errCode, &errMsg)) << errMsg;

  constexpr int kIters = 400;
  std::vector<float> chunk(64, 0.1f);
  std::atomic<bool> appendDone{false};
  std::atomic<int> lookups{0};

  std::thread appender([&]() {
    std::string ec, em;
    for (int i = 0; i < kIters; ++i) {
      if (!pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &ec, &em)) {
        ADD_FAILURE() << em;
        break;
      }
    }
    appendDone.store(true);
  });

  std::thread lookup([&]() {
    while (!appendDone.load()) {
      auto live = pa_get_live_entry(id);
      if (live) {
        (void)live->totalSamplesWritten;
        lookups.fetch_add(1);
      }
      std::this_thread::yield();
    }
    for (int i = 0; i < 20; ++i) {
      EXPECT_NE(pa_get_live_entry(id), nullptr);
      lookups.fetch_add(1);
    }
  });

  appender.join();
  lookup.join();

  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->totalSamplesWritten, static_cast<int64_t>(kIters) * 64);
  EXPECT_GT(lookups.load(), 0);

  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}
