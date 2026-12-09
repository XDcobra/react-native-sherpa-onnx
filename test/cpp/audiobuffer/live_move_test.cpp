/**
 * Moving a live buffer into an offline one (`pa_move_live_to_offline_resampled`):
 * the spool file is deleted only when the SDK made it, the live buffer survives a
 * move that fails, and a move that cannot give one frame at the new rate gives an
 * empty buffer.
 */
#include "AudioRegistry.h"
#include "PaResample.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

// With a 1 GiB budget the file-origin threshold is ~6 MiB (see the transfer mmap test).
constexpr size_t kLargeSamples = (6ULL * 1024ULL * 1024ULL / sizeof(float)) + 4096;
constexpr size_t kSmallSamples = 16000 * 3;  // 3 s: beyond the 1 s ring, far below the threshold

class LiveMoveFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("pa_move_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  static std::vector<float> Ramp(size_t n) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<float>(i % 997) * 0.001f;
    return v;
  }

  /** A finalized live buffer holding `samples`, spooled to `name` unless it is empty. */
  std::string MakeLive(int rate, const std::vector<float> &samples, const std::string &name,
                       bool temporary) {
    PaLiveSpoolOptions spool;
    if (!name.empty()) spool.path = (dir_ / name).string();
    spool.temporary = temporary;
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(rate, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
    for (size_t off = 0; off < samples.size(); off += 16000) {
      const size_t m = std::min<size_t>(16000, samples.size() - off);
      EXPECT_TRUE(pa_append_samples_to_live(id, samples.data() + off, m, rate, &code, &msg))
          << msg;
    }
    EXPECT_TRUE(pa_finalize_live(id, &code, &msg)) << msg;
    return id;
  }

  std::string Spool(const std::string &name) const { return (dir_ / name).string(); }

  static size_t OfflineCount() {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    return g_pa_offline.size();
  }

  fs::path dir_;
};

}  // namespace

TEST_F(LiveMoveFixture, TempSpoolSameRateSmallIsReadAndDeleted) {
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "temp_small.wav", true);
  ASSERT_TRUE(fs::exists(Spool("temp_small.wav")));
  const size_t before = OfflineCount();
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  EXPECT_EQ(OfflineCount(), before + 1);
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_FALSE(e->isMmapBacked());
  ASSERT_EQ(e->numSamples(), static_cast<int>(in.size())) << "the whole recording, not the ring";
  EXPECT_FLOAT_EQ(e->floatPtr()[0], in[0]);
  EXPECT_FLOAT_EQ(e->floatPtr()[in.size() - 1], in.back());
  EXPECT_FALSE(fs::exists(Spool("temp_small.wav"))) << "a temporary spool is freed";
  EXPECT_TRUE(pa_is_live_invalidated(id));
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(LiveMoveFixture, MovedLiveIdStaysInvalidatedAfterTheOfflineIsReleased) {
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "invalidated_after_release.wav", true);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  EXPECT_TRUE(pa_release_buffer(off));
  EXPECT_FALSE(pa_release_buffer(id)) << "a moved live id is not in the registry any more";
  EXPECT_TRUE(pa_is_live_invalidated(id));
  EXPECT_FALSE(pa_finalize_live(id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_FALSE(pa_finalize_live("live_never_existed", &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_NOT_FOUND");
}

TEST_F(LiveMoveFixture, CallerSpoolSameRateSmallIsKept) {
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "caller_small.wav", false);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->numSamples(), static_cast<int>(in.size()));
  EXPECT_TRUE(fs::exists(Spool("caller_small.wav"))) << "a caller's file is never deleted";
  EXPECT_TRUE(pa_release_buffer(off));
  EXPECT_TRUE(fs::exists(Spool("caller_small.wav")));
}

TEST_F(LiveMoveFixture, TempSpoolSameRateLargeIsAdoptedAndDeletedOnRelease) {
  const auto in = Ramp(kLargeSamples);
  const std::string id = MakeLive(16000, in, "temp_large.wav", true);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->isMmapBacked());
  ASSERT_EQ(e->numSamples(), static_cast<int>(in.size()));
  EXPECT_FLOAT_EQ(e->floatPtr()[in.size() / 2], in[in.size() / 2]);
  EXPECT_TRUE(fs::exists(Spool("temp_large.wav"))) << "adopted, not copied";
  e.reset();
  EXPECT_TRUE(pa_release_buffer(off));
  EXPECT_FALSE(fs::exists(Spool("temp_large.wav"))) << "freed with the offline buffer";
}

TEST_F(LiveMoveFixture, CallerSpoolSameRateLargeIsAdoptedAndKept) {
  const auto in = Ramp(kLargeSamples);
  const std::string id = MakeLive(16000, in, "caller_large.wav", false);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->isMmapBacked());
  EXPECT_EQ(e->numSamples(), static_cast<int>(in.size()));
  e.reset();
  EXPECT_TRUE(pa_release_buffer(off));
  EXPECT_TRUE(fs::exists(Spool("caller_large.wav"))) << "a caller's file is never deleted";
}

TEST_F(LiveMoveFixture, ResampledSmallTempDeletedCallerKept) {
  const auto in = Ramp(48000 * 3);
  const std::string tmpId = MakeLive(48000, in, "rs_temp.wav", true);
  const std::string callerId = MakeLive(48000, in, "rs_caller.wav", false);
  std::string a, b, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(tmpId, 16000, &a, &code, &msg)) << msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(callerId, 16000, &b, &code, &msg)) << msg;
  for (const auto &id : {a, b}) {
    auto e = pa_get_offline_entry(id);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->sampleRate, 16000);
    EXPECT_EQ(e->numSamples(), 48000);
  }
  EXPECT_FALSE(fs::exists(Spool("rs_temp.wav")));
  EXPECT_TRUE(fs::exists(Spool("rs_caller.wav")));
  EXPECT_TRUE(pa_release_buffer(a));
  EXPECT_TRUE(pa_release_buffer(b));
  EXPECT_TRUE(fs::exists(Spool("rs_caller.wav")));
}

TEST_F(LiveMoveFixture, ResampledLargeTempDeletedCallerKept) {
  const size_t n = 3 * 1024 * 1024;  // 12 MiB of float samples: over the file threshold
  const auto in = Ramp(n);
  const std::string tmpId = MakeLive(48000, in, "rl_temp.wav", true);
  const std::string callerId = MakeLive(48000, in, "rl_caller.wav", false);
  std::string a, b, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(tmpId, 16000, &a, &code, &msg)) << msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(callerId, 16000, &b, &code, &msg)) << msg;
  for (const auto &id : {a, b}) {
    auto e = pa_get_offline_entry(id);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->sampleRate, 16000);
    EXPECT_EQ(e->numSamples(), static_cast<int>(n / 3));
  }
  EXPECT_FALSE(fs::exists(Spool("rl_temp.wav")));
  EXPECT_TRUE(fs::exists(Spool("rl_caller.wav")));
  EXPECT_TRUE(pa_release_buffer(a));
  EXPECT_TRUE(pa_release_buffer(b));
}

TEST_F(LiveMoveFixture, RingOnlyMoveCopiesTheRing) {
  const auto in = Ramp(16000);
  const std::string id = MakeLive(16000, in, "", false);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->numSamples(), 16000);
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(LiveMoveFixture, TooFewFramesGiveAnEmptyBufferNotAnError) {
  const std::string empty = MakeLive(16000, {}, "", false);
  const std::string spooledEmpty = MakeLive(16000, {}, "empty_spool.wav", true);
  const std::string oneFrame = MakeLive(48000, std::vector<float>(1, 0.5f), "", false);
  std::string a, b, c, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(empty, 0, &a, &code, &msg)) << msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(spooledEmpty, 8000, &b, &code, &msg)) << msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(oneFrame, 16000, &c, &code, &msg)) << msg;
  for (const auto &id : {a, b, c}) {
    auto e = pa_get_offline_entry(id);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->numSamples(), 0);
    EXPECT_TRUE(pa_release_buffer(id));
  }
  EXPECT_EQ(pa_get_offline_entry(c), nullptr);
  EXPECT_TRUE(pa_is_live_invalidated(empty));
  EXPECT_TRUE(pa_is_live_invalidated(oneFrame));
  EXPECT_FALSE(fs::exists(Spool("empty_spool.wav"))) << "the temporary spool is still freed";
}

TEST_F(LiveMoveFixture, FailedMoveLeavesTheLiveBufferValid) {
  const auto in = Ramp(kSmallSamples);
  const size_t before = OfflineCount();
  std::string off, code, msg;

  // Not finalized.
  PaLiveSpoolOptions spool;
  std::string rec;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &rec, &code, &msg)) << msg;
  ASSERT_TRUE(pa_append_samples_to_live(rec, in.data(), 1000, 16000, &code, &msg)) << msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(rec, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_TRANSFER_INVALID_STATE");
  EXPECT_NE(pa_get_live_entry(rec), nullptr);
  EXPECT_FALSE(pa_is_live_invalidated(rec));

  // An open cursor.
  const std::string cur = MakeLive(16000, in, "cursor.wav", true);
  auto live = pa_get_live_entry(cur);
  ASSERT_NE(live, nullptr);
  const int cursor = live->createCursorHandle();
  EXPECT_FALSE(pa_move_live_to_offline_resampled(cur, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_TRANSFER_CURSORS_ACTIVE");
  EXPECT_NE(pa_get_live_entry(cur), nullptr);
  EXPECT_TRUE(fs::exists(Spool("cursor.wav")));
  live->releaseCursor(cursor);
  ASSERT_TRUE(pa_move_live_to_offline_resampled(cur, 0, &off, &code, &msg)) << msg;
  EXPECT_TRUE(pa_release_buffer(off));

  // The spool file went missing: nothing to read, nothing lost.
  const std::string lost = MakeLive(16000, in, "lost.wav", false);
  fs::remove(Spool("lost.wav"));
  EXPECT_FALSE(pa_move_live_to_offline_resampled(lost, 16000, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE");
  EXPECT_NE(pa_get_live_entry(lost), nullptr);
  EXPECT_FALSE(pa_is_live_invalidated(lost));

  // Unknown, then already moved.
  EXPECT_FALSE(pa_move_live_to_offline_resampled("live_nope", 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_NOT_FOUND");
  const std::string once = MakeLive(16000, in, "", false);
  ASSERT_TRUE(pa_move_live_to_offline_resampled(once, 0, &off, &code, &msg)) << msg;
  EXPECT_TRUE(pa_release_buffer(off));
  EXPECT_FALSE(pa_move_live_to_offline_resampled(once, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");

  EXPECT_EQ(OfflineCount(), before) << "no failed move registered an offline buffer";
  EXPECT_TRUE(pa_release_buffer(rec));
  EXPECT_TRUE(pa_release_buffer(lost));
}

TEST_F(LiveMoveFixture, MultiChannelThatNeedsResamplingIsRejectedBeforeAnythingMoves) {
  // pa_create_live is mono only; a multi-channel entry is injected to reach the check.
  auto stereo = std::make_shared<PaLiveEntry>("live_stereo_inject", 48000, 2, 1.0, "", false, 0,
                                              nullptr);
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_live["live_stereo_inject"] = stereo;
  }
  stereo->finalize_();
  const size_t before = OfflineCount();
  std::string off, code, msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled("live_stereo_inject", 16000, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_NE(pa_get_live_entry("live_stereo_inject"), nullptr);
  EXPECT_FALSE(pa_is_live_invalidated("live_stereo_inject"));
  EXPECT_EQ(OfflineCount(), before);
  // At its own rate the same buffer moves.
  EXPECT_TRUE(pa_move_live_to_offline_resampled("live_stereo_inject", 0, &off, &code, &msg)) << msg;
  auto e = pa_get_offline_entry(off);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->channelCount, 2);
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(LiveMoveFixture, CreateRejectsASpoolThatCannotBeOpened) {
  PaLiveSpoolOptions spool;
  spool.path = (dir_ / "no_such_dir" / "spool.wav").string();
  spool.temporary = true;
  std::string id, code, msg;
  size_t liveBefore = 0;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    liveBefore = g_pa_live.size();
  }
  EXPECT_FALSE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_SPOOL_UNAVAILABLE");
  EXPECT_TRUE(id.empty());
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    EXPECT_EQ(g_pa_live.size(), liveBefore) << "no live buffer was registered";
  }
  // Retention 'none' (no path) is the only case that records without a spool.
  EXPECT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg))
      << msg;
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveMoveFixture, TemporaryPathSpoolIsDeletedOnRelease) {
  // An SDK-internal accumulator: a path spool the SDK owns (temporary = true).
  const auto in = Ramp(kSmallSamples);
  const std::string released = MakeLive(16000, in, "acc_released.wav", true);
  ASSERT_TRUE(fs::exists(Spool("acc_released.wav")));
  EXPECT_TRUE(pa_release_buffer(released));
  EXPECT_FALSE(fs::exists(Spool("acc_released.wav"))) << "release frees an SDK-owned spool";

  const std::string empty = MakeLive(16000, {}, "acc_empty.wav", true);
  ASSERT_TRUE(fs::exists(Spool("acc_empty.wav")));
  EXPECT_TRUE(pa_release_buffer(empty));
  EXPECT_FALSE(fs::exists(Spool("acc_empty.wav")));
}

TEST_F(LiveMoveFixture, FailedMoveKeepsATemporarySpoolUntilRelease) {
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "acc_failed.wav", true);
  std::string off, code, msg;
  // A rate change of a multi-channel source cannot happen here (mono only), so refuse the
  // move through a bad rate: the live buffer and its SDK-owned spool are untouched.
  EXPECT_FALSE(pa_move_live_to_offline_resampled(id, -1, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_NE(pa_get_live_entry(id), nullptr);
  EXPECT_TRUE(fs::exists(Spool("acc_failed.wav"))) << "a failed move deletes nothing";
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_FALSE(fs::exists(Spool("acc_failed.wav"))) << "release then frees the SDK-owned spool";
}

TEST_F(LiveMoveFixture, NegativeTargetRateIsRejectedAndTheLiveBufferStaysValid) {
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "neg_rate.wav", true);
  std::string off, code, msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(id, -16000, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_NE(pa_get_live_entry(id), nullptr);
  EXPECT_FALSE(pa_is_live_invalidated(id));
  EXPECT_TRUE(fs::exists(Spool("neg_rate.wav")));
  EXPECT_FALSE(pa_create_offline_from_samples_resampled(in.data(), in.size(), 16000, -1, nullptr,
                                                        &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(LiveMoveFixture, MoveHandsOutTheIdOnlyOnSuccess) {
  const auto in = Ramp(kSmallSamples);
  const std::string ok = MakeLive(16000, in, "", false);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(ok, 0, &off, &code, &msg)) << msg;
  EXPECT_FALSE(off.empty());
  EXPECT_TRUE(pa_release_buffer(off));

  std::string failedId, rec;
  PaLiveSpoolOptions spool;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &rec, &code, &msg)) << msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(rec, 0, &failedId, &code, &msg));  // not finalized
  EXPECT_TRUE(failedId.empty());
  EXPECT_TRUE(pa_release_buffer(rec));
}

TEST_F(LiveMoveFixture, FinalizedLiveHasASealedSpoolHeader) {
  // FINISHED is published after the spool header is written: a reader that sees the state
  // finds the data size in the header.
  const auto in = Ramp(kSmallSamples);
  const std::string id = MakeLive(16000, in, "sealed.wav", false);
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->state, PaLiveEntry::FINISHED);
  std::ifstream f(Spool("sealed.wav"), std::ios::binary);
  f.seekg(40);
  uint32_t dataSize = 0;
  f.read(reinterpret_cast<char *>(&dataSize), 4);
  EXPECT_EQ(dataSize, in.size() * sizeof(float));
  EXPECT_TRUE(pa_release_buffer(id));
}
