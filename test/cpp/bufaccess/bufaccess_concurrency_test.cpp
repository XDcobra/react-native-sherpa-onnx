/**
 * Races of the start-time buffer access: a cursor open against a move, against a release while
 * the starter holds the entry, and the text state read against finalize. Each outcome must be
 * one of the serial ones; never a cursor on a moved entry or on an id that is gone.
 * Build with -DBUFACCESS_SANITIZE=thread to check the data races and the lock order.
 */
#include "AudioRegistry.h"
#include "BufAccess.h"
#include "PaResample.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kRounds = 200;

class BufAccessRaceFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("bufaccess_race_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
    txt_configure_cache_dir(dir_.string());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  static std::string FinishedLive() {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg));
    std::vector<float> chunk(1600, 0.2f);
    EXPECT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
    EXPECT_TRUE(pa_finalize_live(id, &code, &msg));
    return id;
  }

  fs::path dir_;
};

}  // namespace

TEST_F(BufAccessRaceFixture, CursorOpenAndMoveNeverBothWin) {
  int cursorWins = 0;
  int moveWins = 0;
  for (int round = 0; round < kRounds; ++round) {
    const std::string id = FinishedLive();
    std::atomic<bool> go{false};
    BufFail openResult = BufFail::Internal;
    int cursor = -1;
    std::shared_ptr<PaLiveEntry> entry;
    bool moved = false;
    std::string moveCode, moveMsg, off;

    std::thread opener([&] {
      while (!go.load()) {
      }
      openResult = pa_open_live_cursor(id, Need::Any, {}, &entry, &cursor);
    });
    std::thread mover([&] {
      while (!go.load()) {
      }
      moved = pa_move_live_to_offline_resampled(id, 0, &off, &moveCode, &moveMsg);
    });
    go.store(true);
    opener.join();
    mover.join();

    if (openResult == BufFail::None) {
      ++cursorWins;
      EXPECT_FALSE(moved) << "a move committed although a cursor was opened";
      EXPECT_EQ(moveCode, "AUDIO_TRANSFER_CURSORS_ACTIVE");
      ASSERT_NE(entry, nullptr);
      EXPECT_FALSE(entry->moved_);
      entry->releaseCursor(cursor);
      pa_release_buffer(id);
    } else {
      ++moveWins;
      EXPECT_EQ(openResult, BufFail::Moved);
      EXPECT_TRUE(moved) << moveCode << " " << moveMsg;
      EXPECT_EQ(cursor, -1);
      if (entry) EXPECT_EQ(entry->activeCursorCount(), 0);
      pa_release_buffer(off);
    }
  }
  EXPECT_EQ(cursorWins + moveWins, kRounds);
}

TEST_F(BufAccessRaceFixture, ReleaseWhileTheStarterHoldsTheEntryNeverLeavesACursorOnAGoneId) {
  for (int round = 0; round < kRounds; ++round) {
    std::string id, code, msg;
    ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg));
    // A starter (or worker) that resolved the entry earlier keeps it alive: released_ stays
    // false after the release, so only the registry recheck can refuse the cursor.
    auto holder = pa_get_live_entry(id);
    ASSERT_NE(holder, nullptr);
    std::atomic<bool> go{false};
    std::atomic<bool> releaseDone{false};
    bool releaseDoneBeforeOpen = false;
    BufFail openResult = BufFail::Internal;
    int cursor = -1;

    std::thread opener([&] {
      while (!go.load()) {
      }
      releaseDoneBeforeOpen = releaseDone.load();
      openResult = pa_open_live_cursor(id, Need::Recording, {16000, 1}, nullptr, &cursor);
    });
    std::thread releaser([&] {
      while (!go.load()) {
      }
      pa_release_buffer(id);
      releaseDone.store(true);
    });
    go.store(true);
    opener.join();
    releaser.join();

    EXPECT_TRUE(openResult == BufFail::None || openResult == BufFail::NotFound)
        << static_cast<int>(openResult);
    if (releaseDoneBeforeOpen) {
      EXPECT_EQ(openResult, BufFail::NotFound) << "cursor made on a released id";
    }
    if (openResult == BufFail::None) {
      // Opened before the release: that is a release mid-run.
      holder->releaseCursor(cursor);
    } else {
      EXPECT_EQ(cursor, -1);
      EXPECT_EQ(holder->activeCursorCount(), 0);
    }
    EXPECT_EQ(pa_open_live_cursor(id, Need::Any, {}, nullptr, &cursor), BufFail::NotFound);
  }
}

TEST_F(BufAccessRaceFixture, LeaseHeldByAnotherThreadBlocksTheMoveUntilReset) {
  for (int round = 0; round < kRounds / 4; ++round) {
    const std::string id = FinishedLive();
    const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Any, {}, true};
    constexpr StartCodes codes = SO_START_CODES("TESTMOD");
    StartLease lease;
    ASSERT_FALSE(buf_acquire_start(codes, &spec, &id, 1, &lease));
    std::string code, msg, off;
    std::thread mover([&] { EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)); });
    mover.join();
    EXPECT_EQ(code, "AUDIO_TRANSFER_CURSORS_ACTIVE");
    std::thread resetter([&] { lease.reset(); });
    resetter.join();
    EXPECT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
    pa_release_buffer(off);
  }
}

TEST_F(BufAccessRaceFixture, TextStateReadRacesFinalizeWithoutADataRace) {
  for (int round = 0; round < kRounds; ++round) {
    std::string id, err;
    ASSERT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    auto entry = txt_get_live_entry(id);
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
    std::thread reader([&] {
      while (!go.load()) {
      }
      // The readers a bridge uses today and the shared check.
      while (!stop.load()) {
        (void)txt_live_is_recording(entry);
        (void)buf_check_live_text(id, Need::Recording, nullptr);
        (void)(entry->state == TxtLiveEntry::FINISHED);
      }
    });
    go.store(true);
    ASSERT_TRUE(txt_finalize_live(id, &err)) << err;
    stop.store(true);
    reader.join();
    EXPECT_FALSE(txt_live_is_recording(entry));
    EXPECT_EQ(buf_check_live_text(id, Need::Recording, nullptr), BufFail::NotRecording);
    txt_release_buffer(id);
  }
}

TEST_F(BufAccessRaceFixture, TextCursorOpenRacesRelease) {
  for (int round = 0; round < kRounds; ++round) {
    std::string id, err;
    ASSERT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    auto holder = txt_get_live_entry(id);
    std::atomic<bool> go{false};
    std::atomic<bool> releaseDone{false};
    bool releaseDoneBeforeOpen = false;
    BufFail openResult = BufFail::Internal;
    int cursor = -1;
    std::thread opener([&] {
      while (!go.load()) {
      }
      releaseDoneBeforeOpen = releaseDone.load();
      openResult = txt_open_live_cursor(id, Need::Recording, nullptr, &cursor);
    });
    std::thread releaser([&] {
      while (!go.load()) {
      }
      txt_release_buffer(id);
      releaseDone.store(true);
    });
    go.store(true);
    opener.join();
    releaser.join();
    if (releaseDoneBeforeOpen) EXPECT_EQ(openResult, BufFail::NotFound);
    if (openResult == BufFail::None) {
      holder->releaseSegmentCursor(cursor);
    } else {
      EXPECT_EQ(cursor, -1);
    }
  }
}
