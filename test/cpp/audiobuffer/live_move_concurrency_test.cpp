/**
 * The move of a live buffer while other threads hold the entry: appends, finalize, cursors
 * and releases race with it. After the commit no cursor can be made on the moved entry, its
 * storage is freed only by the last holder, a second move reports the id as invalidated, and
 * an append that loses the race to finalize writes to neither the ring nor the spool.
 * Run under ThreadSanitizer for the data races.
 */
#include "AudioRegistry.h"
#include "PaLiveEntry.h"
#include "PaResample.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

class MoveConcurrencyFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("pa_moveconc_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  std::string MakeLive(int index, bool temporary, bool spooled) {
    PaLiveSpoolOptions spool;
    if (spooled) spool.path = (dir_ / ("s" + std::to_string(index) + ".wav")).string();
    spool.temporary = temporary;
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
    return id;
  }

  size_t FilesLeft() const {
    size_t n = 0;
    for (const auto &e : fs::directory_iterator(dir_)) {
      (void)e;
      ++n;
    }
    return n;
  }

  fs::path dir_;
};

}  // namespace

TEST_F(MoveConcurrencyFixture, MovedEntryRefusesCursorsAndIsFreedByItsLastHolder) {
  const std::string id = MakeLive(0, true, true);
  std::vector<float> chunk(16000, 0.5f);
  std::string code, msg, off;
  for (int k = 0; k < 3; ++k) {
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  }
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  const std::string spoolPath = (dir_ / "s0.wav").string();
  auto holder = pa_get_live_entry(id);  // a worker that resolved the entry before the move
  ASSERT_NE(holder, nullptr);

  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 8000, &off, &code, &msg)) << msg;
  // The move is not the last holder: the ring is still there for the worker. The temporary
  // spool was copied and is unlinked at the commit, not when the last holder lets go.
  EXPECT_FALSE(holder->released_);
  EXPECT_FALSE(fs::exists(spoolPath)) << "a copied temporary spool does not wait for the holder";
  EXPECT_EQ(holder->snapshotRing().size(), 16000u);
  EXPECT_EQ(holder->createCursorHandle(), -1) << "a moved entry hands out no cursor";
  EXPECT_EQ(holder->activeCursorCount(), 0);

  holder.reset();  // the destructor frees the ring now
  EXPECT_EQ(pa_get_offline_entry(off)->sampleRate, 8000);
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(MoveConcurrencyFixture, MoveHoldingTheLastReferenceFreesTheStorageAtOnce) {
  const std::string id = MakeLive(1, true, true);
  std::vector<float> chunk(16000, 0.5f);
  std::string code, msg, off;
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 8000, &off, &code, &msg)) << msg;
  EXPECT_FALSE(fs::exists(dir_ / "s1.wav"));
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(MoveConcurrencyFixture, ReleasedEntryRefusesCursors) {
  const std::string id = MakeLive(2, false, false);
  auto holder = pa_get_live_entry(id);
  ASSERT_NE(holder, nullptr);
  EXPECT_GE(holder->createCursorHandle(), 0);
  holder->release();
  EXPECT_EQ(holder->createCursorHandle(), -1);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(MoveConcurrencyFixture, SecondMoveOfAMovedBufferReportsInvalidated) {
  const std::string id = MakeLive(3, false, true);
  std::vector<float> chunk(1600, 0.5f);
  std::string code, msg, off, again;
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 0, &again, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(MoveConcurrencyFixture, ConcurrentMovesOfOneBufferMoveItOnce) {
  for (int round = 0; round < 40; ++round) {
    const std::string id = MakeLive(100 + round, round % 2 == 0, true);
    std::vector<float> chunk(4000, 0.5f);
    std::string code, msg;
    for (int k = 0; k < 4; ++k) {
      ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
    }
    ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
    std::atomic<int> moved{0};
    std::atomic<int> invalidated{0};
    std::atomic<int> other{0};
    std::mutex otherMutex;
    std::string otherWhat;
    std::string offA, offB;
    auto run = [&](std::string *off) {
      std::string c, m;
      if (pa_move_live_to_offline_resampled(id, round % 3 == 0 ? 8000 : 0, off, &c, &m)) {
        ++moved;
      } else if (c == "AUDIO_BUFFER_INVALIDATED") {
        ++invalidated;
      } else {
        ++other;
        std::lock_guard<std::mutex> lock(otherMutex);
        otherWhat += c + ": " + m + "; ";
      }
    };
    std::thread a(run, &offA);
    std::thread b(run, &offB);
    a.join();
    b.join();
    EXPECT_EQ(moved.load(), 1);
    EXPECT_EQ(invalidated.load(), 1);
    EXPECT_EQ(other.load(), 0) << otherWhat;
    pa_release_buffer(offA);
    pa_release_buffer(offB);
  }
}

TEST_F(MoveConcurrencyFixture, AppendRacingFinalizeLeavesTheSpoolWithTheWholeSession) {
  for (int round = 0; round < 60; ++round) {
    const std::string id = MakeLive(200 + round, true, true);
    auto live = pa_get_live_entry(id);
    ASSERT_NE(live, nullptr);
    std::vector<float> chunk(1000, 0.1f);
    std::thread app([&] {
      std::string c, m;
      for (int k = 0; k < 100; ++k) {
        if (!pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &c, &m)) break;
      }
    });
    std::thread fin([&] {
      std::this_thread::sleep_for(std::chrono::microseconds(100 + round * 5));
      std::string c, m;
      pa_finalize_live(id, &c, &m);
    });
    app.join();
    fin.join();
    ASSERT_EQ(live->state, PaLiveEntry::FINISHED);
    // Every counted sample is in the sealed file: nothing reached the ring after the seal.
    EXPECT_EQ(live->spoolSamplesWritten.load(), live->totalSamplesWritten.load());
    EXPECT_FALSE(live->spoolFailed);
    live.reset();
    EXPECT_TRUE(pa_release_buffer(id));
  }
  EXPECT_EQ(FilesLeft(), 0u);
}

TEST_F(MoveConcurrencyFixture, MoveRacesAppendFinalizeCursorsAndRelease) {
  std::vector<float> chunk(4000, 0.25f);
  int moved = 0;
  for (int i = 0; i < 80; ++i) {
    const bool spooled = (i % 3) != 0;
    const std::string id = MakeLive(300 + i, true, spooled);
    std::atomic<bool> stop{false};
    std::thread app([&] {
      std::string c, m;
      for (int k = 0; k < 50 && !stop; ++k) {
        if (!pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &c, &m)) break;
      }
    });
    std::thread fin([&] {
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      std::string c, m;
      pa_finalize_live(id, &c, &m);
    });
    std::thread cur([&] {
      for (int k = 0; k < 50; ++k) {
        auto live = pa_get_live_entry(id);
        if (!live) break;
        const int cid = live->createCursorHandle();
        if (cid < 0) break;
        float buf[256];
        live->drainCursorInto(cid, buf, 256);
        live->releaseCursor(cid);
      }
    });
    std::atomic<bool> moveDone{false};
    std::thread mv([&] {
      for (int k = 0; k < 4000 && !moveDone; ++k) {
        std::string off, c, m;
        if (pa_move_live_to_offline_resampled(id, (i % 4 == 0) ? 8000 : 0, &off, &c, &m)) {
          ++moved;
          pa_release_buffer(off);
          break;
        }
        if (c == "AUDIO_TRANSFER_INVALID_STATE") {
          std::this_thread::yield();
          continue;
        }
        if (c == "AUDIO_TRANSFER_CURSORS_ACTIVE") continue;
        // Released by the releaser below, or moved: both end the attempts.
        EXPECT_TRUE(c == "AUDIO_BUFFER_NOT_FOUND" || c == "AUDIO_BUFFER_INVALIDATED") << c << m;
        break;
      }
    });
    std::thread rel([&] {
      if (i % 5 == 0) {
        std::this_thread::sleep_for(std::chrono::microseconds(400));
        pa_release_buffer(id);
      }
    });
    app.join();
    fin.join();
    cur.join();
    mv.join();
    rel.join();
    stop = true;
    pa_release_buffer(id);
  }
  EXPECT_GT(moved, 0);
  EXPECT_EQ(FilesLeft(), 0u) << "every spool file of the run was freed or deleted";
}
