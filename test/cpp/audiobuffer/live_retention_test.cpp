/**
 * Live audio buffer spool retention: `{ mode: 'maxDuration', maxMs }` and
 * `{ mode: 'path', trim: { maxMs } }` keep the newest `maxMs` on disk (the native
 * spool cap is in seconds: `PaLiveSpoolOptions::maxSeconds`);
 * a spool turned on mid-session and a temporary spool keep their bookkeeping.
 */
#include "AudioRegistry.h"
#include "PaLiveRetention.h"
#include "PaResample.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

class LiveRetentionFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    cacheDir_ = fs::temp_directory_path() / ("pa_ret_" + std::to_string(::getpid()));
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

// Appends `seconds` of 16 kHz PCM whose sample i has the value i (exact in a float).
void AppendRamp(const std::string &id, int64_t *next, double seconds, int chunk = 1600) {
  std::string errCode;
  std::string errMsg;
  const int64_t end = *next + static_cast<int64_t>(seconds * 16000);
  std::vector<float> buf;
  while (*next < end) {
    const int n = static_cast<int>(std::min<int64_t>(chunk, end - *next));
    buf.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) buf[static_cast<size_t>(i)] = static_cast<float>(*next + i);
    ASSERT_TRUE(pa_append_samples_to_live(id, buf.data(), buf.size(), 16000, &errCode, &errMsg))
        << errMsg;
    *next += n;
  }
}

std::vector<float> DrainAll(const std::string &id, int cursor) {
  std::string errCode;
  std::string errMsg;
  std::vector<float> out;
  std::vector<float> buf(1000);
  for (;;) {
    int copied = 0;
    EXPECT_TRUE(pa_drain_cursor_into(id, cursor, buf.data(), static_cast<int>(buf.size()),
                                     &copied, &errCode, &errMsg))
        << errMsg;
    if (copied <= 0) break;
    out.insert(out.end(), buf.begin(), buf.begin() + copied);
  }
  return out;
}

bool Contiguous(const std::vector<float> &v) {
  for (size_t i = 1; i < v.size(); ++i) {
    if (v[i] != v[i - 1] + 1.0f) return false;
  }
  return true;
}

// The float payload behind the 44-byte WAV header of a finalized spool.
std::vector<float> ReadSpoolSamples(const std::string &path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const auto size = static_cast<int64_t>(f.tellg());
  if (size <= 44 || (size - 44) % static_cast<int64_t>(sizeof(float)) != 0) return {};
  std::vector<float> out(static_cast<size_t>(size - 44) / sizeof(float));
  f.seekg(44);
  f.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(size - 44));
  return f ? out : std::vector<float>{};
}

}  // namespace

TEST_F(LiveRetentionFixture, ResolvesPathOwnershipAndCaps) {
  const auto directory = cacheDir_.string();
  const auto path = (cacheDir_ / "caller.wav").string();
  PaLiveSpoolOptions spool;
  for (const char *mode : {"auto", "session"}) {
    ASSERT_EQ(ResolveLiveRetention(mode, "", 0, "", 0, false, directory, &spool), nullptr);
    EXPECT_EQ(fs::path(spool.path).parent_path(), cacheDir_);
    EXPECT_TRUE(spool.temporary);
    EXPECT_EQ(spool.maxSeconds, 0);
    ASSERT_EQ(ResolveLiveRetention(mode, path, 0, "", 0, true, directory, &spool), nullptr);
    EXPECT_EQ(spool.path, path);
    EXPECT_FALSE(spool.temporary);
  }
  for (bool owned : {false, true}) {
    ASSERT_EQ(ResolveLiveRetention("path", path, 0, "maxDuration", 500, owned, "", &spool), nullptr);
    EXPECT_EQ(spool.path, path);
    EXPECT_EQ(spool.temporary, owned);
    EXPECT_EQ(spool.maxSeconds, 0.5);
  }
  ASSERT_EQ(ResolveLiveRetention("maxDuration", path, 500, "", 0, false, "", &spool), nullptr);
  EXPECT_EQ(spool.maxSeconds, 0.5);
  EXPECT_FALSE(spool.temporary);
  EXPECT_NE(ResolveLiveRetention("maxDuration", path, 0, "", 0, false, "", &spool), nullptr);
  ASSERT_EQ(ResolveLiveRetention("maxDuration", path, std::numeric_limits<double>::denorm_min(),
                                 "", 0, false, "", &spool), nullptr);
  EXPECT_GT(spool.maxSeconds, 0);
  EXPECT_NE(ResolveLiveRetention("path", "", 0, "", 0, false, directory, &spool), nullptr);
  ASSERT_EQ(ResolveLiveRetention("none", path, 0, "", 0, false, "", &spool), nullptr);
  EXPECT_TRUE(spool.path.empty());
}

TEST_F(LiveRetentionFixture, HugeFiniteCapKeepsAllAudio) {
  const auto path = (cacheDir_ / "uncut.wav").string();
  PaLiveSpoolOptions spool;
  ASSERT_EQ(ResolveLiveRetention("maxDuration", path, std::numeric_limits<double>::max(),
                                 "", 0, false, "", &spool), nullptr);
  std::string id, code, message;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &message)) << message;
  int64_t next = 0;
  AppendRamp(id, &next, 2);
  ASSERT_TRUE(pa_finalize_live(id, &code, &message)) << message;
  EXPECT_EQ(ReadSpoolSamples(path).size(), 32000u);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveRetentionFixture, MaxSecondsKeepsTheNewestSecondsOnDisk) {
  const std::string spoolPath = (cacheDir_ / "live_spool_capped.wav").string();
  PaLiveSpoolOptions spool;
  spool.path = spoolPath;
  spool.maxSeconds = 2;
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << errMsg;
  int64_t next = 0;
  AppendRamp(id, &next, 10);
  // At least the cap (2 s), at most a quarter more, never the whole 10 s.
  const auto bytes = static_cast<int64_t>(fs::file_size(spoolPath));
  EXPECT_GE(bytes, 44 + 4 * 32000);
  EXPECT_LE(bytes, 44 + 4 * 40000);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  const auto kept = ReadSpoolSamples(spoolPath);
  ASSERT_GE(kept.size(), 32000u);
  ASSERT_LE(kept.size(), 40000u);
  EXPECT_EQ(kept.back(), 159999.0f) << "the newest sample is kept";
  EXPECT_EQ(kept.front(), static_cast<float>(160000 - kept.size()));
  EXPECT_TRUE(Contiguous(kept));
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->totalSamplesWritten, 160000) << "the session count stays";
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_TRUE(fs::exists(spoolPath)) << "a caller's path is kept";
}

TEST_F(LiveRetentionFixture, MaxSecondsTransferHoldsTheKeptTail) {
  PaLiveSpoolOptions spool;
  spool.path = (cacheDir_ / "live_spool_capped_transfer.wav").string();
  spool.maxSeconds = 1.5;
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << errMsg;
  int64_t next = 0;
  AppendRamp(id, &next, 6, 999);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  std::string offlineId;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &offlineId, &errCode, &errMsg)) << errMsg;
  auto offline = pa_get_offline_entry(offlineId);
  ASSERT_NE(offline, nullptr);
  const int n = offline->numSamples();
  EXPECT_GE(n, 24000);
  EXPECT_LE(n, 30000);
  const float *p = offline->floatPtr();
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(p[n - 1], 95999.0f);
  EXPECT_EQ(p[0], static_cast<float>(96000 - n));
  EXPECT_TRUE(pa_release_buffer(offlineId));
}

TEST_F(LiveRetentionFixture, ACursorBehindTheCapMovesToTheOldestKept) {
  PaLiveSpoolOptions spool;
  spool.path = (cacheDir_ / "live_spool_capped_cursor.wav").string();
  spool.maxSeconds = 2;
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << errMsg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  const int early = live->createCursorHandle();  // at sample 0
  int64_t next = 0;
  AppendRamp(id, &next, 10);
  const int late = live->createCursorHandle();
  const auto fromEarly = DrainAll(id, early);
  const auto fromLate = DrainAll(id, late);
  ASSERT_FALSE(fromEarly.empty());
  // Samples the spool deleted are gone: the cursor goes on from the oldest kept one.
  EXPECT_GE(fromEarly.front(), 160000.0f - 40000.0f);
  EXPECT_LE(fromEarly.front(), 160000.0f - 32000.0f);
  EXPECT_EQ(fromEarly.back(), 159999.0f);
  EXPECT_TRUE(Contiguous(fromEarly));
  EXPECT_EQ(fromLate, fromEarly) << "a new cursor starts at the oldest kept sample";
  live->releaseCursor(early);
  live->releaseCursor(late);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveRetentionFixture, AppendWhileDrainingNeverRepeatsOrGoesBack) {
  PaLiveSpoolOptions spool;
  spool.path = (cacheDir_ / "live_spool_capped_race.wav").string();
  spool.maxSeconds = 1;
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << errMsg;
  auto live = pa_get_live_entry(id);
  const int cursor = live->createCursorHandle();
  std::atomic<bool> done{false};
  std::thread producer([&] {
    int64_t next = 0;
    AppendRamp(id, &next, 20, 160);
    done.store(true);
  });
  std::vector<float> buf(97);
  bool ordered = true;
  float last = -1.0f;
  for (;;) {
    const bool wasDone = done.load();
    int copied = 0;
    std::string ec, em;
    ASSERT_TRUE(pa_drain_cursor_into(id, cursor, buf.data(), static_cast<int>(buf.size()),
                                     &copied, &ec, &em))
        << em;
    for (int i = 0; i < copied; ++i) {
      if (buf[static_cast<size_t>(i)] <= last) ordered = false;
      last = buf[static_cast<size_t>(i)];
    }
    if (copied == 0 && wasDone) break;
  }
  producer.join();
  EXPECT_TRUE(ordered) << "a moving spool never hands out older or repeated samples";
  EXPECT_EQ(last, 319999.0f);
  live->releaseCursor(cursor);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveRetentionFixture, ASpoolEnabledMidSessionCountsFromItsFirstSample) {
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, std::string(), false, 0, &id, &errCode, &errMsg));
  auto live = pa_get_live_entry(id);
  int64_t next = 0;
  AppendRamp(id, &next, 0.5);
  live->enableSpool((cacheDir_ / "live_spool_late.wav").string(), true);
  ASSERT_TRUE(live->hasActiveSpool);
  AppendRamp(id, &next, 3);
  const int cursor = live->createCursorHandle();
  const auto drained = DrainAll(id, cursor);
  ASSERT_FALSE(drained.empty());
  EXPECT_EQ(drained.front(), 8000.0f) << "the spool holds samples from 0.5 s on";
  EXPECT_EQ(drained.back(), 55999.0f);
  EXPECT_TRUE(Contiguous(drained));
  live->releaseCursor(cursor);
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveRetentionFixture, ATemporarySpoolIsDeletedOnRelease) {
  PaLiveSpoolOptions spool;
  spool.path = (cacheDir_ / "live_spool_temp.wav").string();
  spool.temporary = true;
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << errMsg;
  int64_t next = 0;
  AppendRamp(id, &next, 0.5);
  ASSERT_TRUE(fs::exists(spool.path));
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_FALSE(fs::exists(spool.path)) << "an SDK-chosen spool file is not left behind";
}

// Android has no per-entry callback: appends that bypass the Kotlin LiveEntry (JS
// append via JSI, offline append, the live video tap) reach JS through this sink.
TEST_F(LiveRetentionFixture, AppendsWithoutAPlatformWrapperReachTheFramesSink) {
  struct Seen {
    std::string id;
    int rate;
    PaLiveFramesAppendedPayload p;
  };
  std::mutex mu;
  std::vector<Seen> seen;
  pa_set_live_frames_appended_sink(
      [&](const std::string &id, int rate, const PaLiveFramesAppendedPayload &p) {
        std::lock_guard<std::mutex> lock(mu);
        seen.push_back({id, rate, p});
      });
  std::string id, errCode, errMsg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, /*emit=*/true, 0, &id,
                             &errCode, &errMsg));
  std::vector<float> pcm(800, 0.1f);
  // JS append (JSI) at the buffer rate, and at 48 kHz (resampled: 1/3 of the frames).
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg));
  std::vector<float> pcm48(2400, 0.1f);
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm48.data(), pcm48.size(), 48000, &errCode, &errMsg));
  // An offline append.
  std::string json;
  ASSERT_TRUE(pa_create_offline_from_samples(pcm.data(), pcm.size(), 16000, 1, &json, &errCode,
                                             &errMsg));
  const auto at = json.find("\"bufferId\":\"") + 12;
  const std::string offId = json.substr(at, json.find('"', at) - at);
  ASSERT_TRUE(pa_append_offline_to_live(id, offId, &errCode, &errMsg)) << errMsg;
  // An append whose caller sends its own event (the Kotlin LiveEntry): none from here.
  pa_live_append_event_from_caller = true;
  ASSERT_TRUE(pa_append_samples_to_live(id, pcm.data(), pcm.size(), 16000, &errCode, &errMsg));
  pa_live_append_event_from_caller = false;
  pa_set_live_frames_appended_sink(nullptr);

  std::lock_guard<std::mutex> lock(mu);
  ASSERT_EQ(seen.size(), 3u);
  EXPECT_EQ(seen[0].id, id);
  EXPECT_EQ(seen[0].rate, 16000);
  EXPECT_EQ(seen[0].p.appendKind, PaLiveAppendKind::Ingress);
  EXPECT_EQ(seen[0].p.ingressSource, PaLiveIngressSource::Append);
  EXPECT_EQ(seen[0].p.frameCount, 800);
  EXPECT_EQ(seen[0].p.totalSamplesWritten, 800);
  EXPECT_EQ(seen[1].p.frameCount, 800) << "the frames the buffer got, after the resample";
  EXPECT_EQ(seen[2].p.ingressSource, PaLiveIngressSource::AppendOffline);
  EXPECT_EQ(seen[2].p.totalSamplesWritten, 2400);
  EXPECT_TRUE(pa_release_buffer(offId));
  ASSERT_TRUE(pa_finalize_live(id, &errCode, &errMsg));
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveRetentionFixture, RejectsABadCap) {
  for (double bad : {-1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
    PaLiveSpoolOptions spool;
    spool.path = (cacheDir_ / "live_spool_bad.wav").string();
    spool.maxSeconds = bad;
    std::string id, errCode, errMsg;
    EXPECT_FALSE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &errCode, &errMsg)) << bad;
    EXPECT_EQ(errCode, "AUDIO_INVALID_ARGUMENT") << bad;
  }
  EXPECT_TRUE(pa_valid_spool_max_seconds(0));
  EXPECT_TRUE(pa_valid_spool_max_seconds(0.25));
  EXPECT_FALSE(pa_valid_spool_max_seconds(-0.5));
  EXPECT_FALSE(pa_valid_spool_max_seconds(std::nan("")));
  EXPECT_FALSE(pa_valid_spool_max_seconds(std::numeric_limits<double>::infinity()));
}
