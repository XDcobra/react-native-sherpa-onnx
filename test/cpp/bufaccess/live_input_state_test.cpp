/**
 * The input of a running pipeline (common/LiveInputState.h): what a worker that finds nothing to
 * read sees when its input is still recording, finished, released or moved, and the races of a
 * release or a move while a worker drains. A worker never waits for a gone input; a finished
 * recording it holds is read to its end. Build with -DBUFACCESS_SANITIZE=thread for the races.
 */
#include "AudioRegistry.h"
#include "LiveInputState.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kRate = 16000;
constexpr int kChunk = 1600;

class LiveInputFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("live_input_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
    txt_configure_cache_dir(dir_.string());
    seg_configure_cache_dir(dir_.string());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  static std::string LiveAudio() {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(kRate, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg));
    return id;
  }
  static void Append(const std::string &id, int n = kChunk) {
    std::vector<float> chunk(n, 0.25f);
    std::string code, msg;
    EXPECT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), kRate, &code, &msg));
  }
  static void Finalize(const std::string &id) {
    std::string code, msg;
    EXPECT_TRUE(pa_finalize_live(id, &code, &msg));
  }
  static int DrainAll(const std::shared_ptr<PaLiveEntry> &e, int cursor) {
    std::vector<float> dst(kChunk);
    int total = 0;
    for (;;) {
      const int n = e->drainCursorInto(cursor, dst.data(), kChunk);
      if (n <= 0) return total;
      total += n;
    }
  }
  static std::string LiveText() {
    std::string id, err;
    EXPECT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    return id;
  }
  static std::string LiveSeg() {
    std::string id, err;
    EXPECT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
    return id;
  }

  fs::path dir_;
};

}  // namespace

TEST(LiveInputState, CodesAndMessagesPerKind) {
  EXPECT_STREQ("AUDIO_BUFFER_INVALIDATED", so_input_gone_code(SoInputKind::Audio));
  EXPECT_STREQ("TEXT_BUFFER_NOT_FOUND", so_input_gone_code(SoInputKind::Text));
  EXPECT_STREQ("SEGMENT_BUFFER_NOT_FOUND", so_input_gone_code(SoInputKind::Segment));
  EXPECT_EQ("Input live audio buffer live_a was released or moved while the pipeline ran",
            so_input_gone_message(SoInputKind::Audio, "live_a"));
  EXPECT_EQ("Input live text buffer txt_a was released while the pipeline ran",
            so_input_gone_message(SoInputKind::Text, "txt_a"));
  EXPECT_EQ("Input live segment buffer seg_a was released while the pipeline ran",
            so_input_gone_message(SoInputKind::Segment, "seg_a"));
  const SoInputGoneError e = so_input_gone_error(SoInputKind::Audio, "live_a");
  EXPECT_EQ("AUDIO_BUFFER_INVALIDATED", e.code());
  EXPECT_STREQ(so_input_gone_message(SoInputKind::Audio, "live_a").c_str(), e.what());
}

TEST_F(LiveInputFixture, CursorWorkerWaitsWhileRecordingAndFailsOnARelease) {
  const std::string id = LiveAudio();
  auto entry = pa_get_live_entry(id);
  const int cursor = entry->createCursorHandle();
  Append(id);
  EXPECT_EQ(kChunk, DrainAll(entry, cursor));
  EXPECT_FALSE(so_live_audio_cursor_done(entry, cursor));
  // Released while it records: the held entry keeps released_ false and never finishes.
  ASSERT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(-1, pa_live_entry_input_at_end(entry, id, cursor));
  try {
    so_live_audio_cursor_done(entry, cursor);
    FAIL() << "a released input must fail the worker";
  } catch (const SoInputGoneError &e) {
    EXPECT_EQ("AUDIO_BUFFER_INVALIDATED", e.code());
  }
  entry->releaseCursor(cursor);
}

TEST_F(LiveInputFixture, AHeldFinishedRecordingIsReadToItsEndAfterARelease) {
  const std::string id = LiveAudio();
  auto entry = pa_get_live_entry(id);
  const int cursor = entry->createCursorHandle();
  Append(id);
  Append(id);
  Finalize(id);
  // Released before the worker read anything: the held entry still has every sample.
  ASSERT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(0, pa_live_entry_input_at_end(entry, id, cursor));
  // The PCM player's look stays strict: a release before the end of the read fails it.
  EXPECT_EQ(-1, pa_live_entry_cursor_at_end(entry, id, cursor));
  EXPECT_FALSE(so_live_audio_cursor_done(entry, cursor));
  EXPECT_EQ(2 * kChunk, DrainAll(entry, cursor));
  EXPECT_EQ(1, pa_live_entry_input_at_end(entry, id, cursor));
  EXPECT_TRUE(so_live_audio_cursor_done(entry, cursor));
  entry->releaseCursor(cursor);
}

TEST_F(LiveInputFixture, AMoveWhileACursorWorkerReadsIsRefused) {
  const std::string id = LiveAudio();
  auto entry = pa_get_live_entry(id);
  const int cursor = entry->createCursorHandle();
  Append(id);
  Finalize(id);
  std::string off, code, msg;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg));
  EXPECT_EQ("AUDIO_TRANSFER_CURSORS_ACTIVE", code);
  EXPECT_EQ(kChunk, DrainAll(entry, cursor));
  EXPECT_TRUE(so_live_audio_cursor_done(entry, cursor));
  entry->releaseCursor(cursor);
  // Once the worker let go of its cursor the move goes through.
  EXPECT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  pa_release_buffer(off);
}

TEST_F(LiveInputFixture, SegmentDrivenWorkerSeesRecordingFinishedAndGone) {
  // Recording, then released while recording: gone.
  const std::string a = LiveAudio();
  auto held = pa_get_live_entry(a);
  EXPECT_EQ(0, pa_live_entry_input_state(held, a));
  ASSERT_TRUE(pa_release_buffer(a));
  EXPECT_EQ(-1, pa_live_entry_input_state(held, a));
  EXPECT_EQ(-1, pa_live_entry_input_state(nullptr, a));

  // Finished, then moved: the held entry stays finished and its ring readable.
  const std::string b = LiveAudio();
  auto heldB = pa_get_live_entry(b);
  Append(b);
  Finalize(b);
  std::string off, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(b, 0, &off, &code, &msg)) << msg;
  EXPECT_EQ(1, pa_live_entry_input_state(heldB, b));
  EXPECT_EQ(static_cast<size_t>(kChunk), heldB->getSamplesSlice(0, kChunk).size());
  pa_release_buffer(off);

  // Finished, then released: still finished for the holder.
  const std::string c = LiveAudio();
  auto heldC = pa_get_live_entry(c);
  Append(c);
  Finalize(c);
  ASSERT_TRUE(pa_release_buffer(c));
  EXPECT_EQ(1, pa_live_entry_input_state(heldC, c));
}

TEST_F(LiveInputFixture, TextAndSegmentInputsAreGoneOnceReleasedFinishedOrNot) {
  const std::string t = LiveText();
  auto heldT = txt_get_live_entry(t);
  EXPECT_EQ(0, txt_live_input_state(t));
  EXPECT_FALSE(so_live_text_input_done(heldT));
  std::string err;
  ASSERT_TRUE(txt_finalize_live(t, &err)) << err;
  EXPECT_EQ(1, txt_live_input_state(t));
  EXPECT_TRUE(so_live_text_input_done(heldT));
  ASSERT_TRUE(txt_release_buffer(t));
  // A release clears the cursors: nothing more can be read, finished or not.
  EXPECT_EQ(-1, txt_live_input_state(t));
  EXPECT_EQ(-1, txt_live_entry_input_state(heldT, t));
  EXPECT_THROW(so_live_text_input_done(heldT), SoInputGoneError);
  // Another entry under the id is not the held one.
  const std::string other = LiveText();
  EXPECT_EQ(-1, txt_live_entry_input_state(heldT, other));
  txt_release_buffer(other);

  const std::string s = LiveSeg();
  EXPECT_EQ(0, seg_live_input_state(s));
  ASSERT_TRUE(seg_finalize_live(s, &err)) << err;
  EXPECT_EQ(1, seg_live_input_state(s));
  ASSERT_TRUE(seg_release_buffer(s));
  EXPECT_EQ(-1, seg_live_input_state(s));
  EXPECT_EQ(-1, seg_live_input_state("seg_live_never"));
}

namespace {

enum class End { Finished, Gone, Hung };

/**
 * A cursor worker's loop (the shape of every streaming worker): drain from the held entry, on an
 * empty drain look once at the input. Returns how it ended and how many samples it read.
 */
End RunCursorWorker(const std::shared_ptr<PaLiveEntry> &entry, int cursor, int *read) {
  std::vector<float> dst(kChunk);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  *read = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    const int n = entry->drainCursorInto(cursor, dst.data(), kChunk);
    if (n > 0) {
      *read += n;
      continue;
    }
    try {
      if (so_live_audio_cursor_done(entry, cursor)) return End::Finished;
    } catch (const SoInputGoneError &) {
      return End::Gone;
    }
    std::this_thread::yield();
  }
  return End::Hung;
}

}  // namespace

TEST_F(LiveInputFixture, AReleaseWhileAWorkerDrainsEndsItAndNeverHangs) {
  constexpr int kRounds = 100;
  for (int round = 0; round < kRounds; ++round) {
    const std::string id = LiveAudio();
    auto entry = pa_get_live_entry(id);
    const int cursor = entry->createCursorHandle();
    const bool finishFirst = round % 2 == 1;
    std::atomic<bool> go{false};
    int read = 0;
    End end = End::Hung;
    std::thread worker([&] {
      while (!go.load()) {
      }
      end = RunCursorWorker(entry, cursor, &read);
    });
    std::thread app([&] {
      while (!go.load()) {
      }
      for (int i = 0; i < 4; ++i) Append(id);
      if (finishFirst) Finalize(id);
      pa_release_buffer(id);
    });
    go.store(true);
    app.join();
    worker.join();
    ASSERT_NE(End::Hung, end) << "round " << round;
    if (finishFirst) {
      // A finished recording the worker holds is read to its end, whenever the release came.
      EXPECT_EQ(End::Finished, end) << "round " << round;
      EXPECT_EQ(4 * kChunk, read) << "round " << round;
    } else {
      // Released while it recorded: the worker fails, it never waits for more.
      EXPECT_EQ(End::Gone, end) << "round " << round;
    }
    entry->releaseCursor(cursor);
  }
}

TEST_F(LiveInputFixture, AMoveRacingAWorkerNeverTakesItsInputAway) {
  constexpr int kRounds = 100;
  for (int round = 0; round < kRounds; ++round) {
    const std::string id = LiveAudio();
    auto entry = pa_get_live_entry(id);
    const int cursor = entry->createCursorHandle();
    std::atomic<bool> go{false};
    // Set before the worker gives its cursor back: a move can only go through after it.
    std::atomic<bool> workerEnded{false};
    int read = 0;
    End end = End::Hung;
    bool movedWhileReading = false;
    std::string off;
    std::thread worker([&] {
      while (!go.load()) {
      }
      end = RunCursorWorker(entry, cursor, &read);
      workerEnded.store(true);
      // The worker's end gives its cursor back, as every worker does.
      entry->releaseCursor(cursor);
    });
    std::thread app([&] {
      while (!go.load()) {
      }
      for (int i = 0; i < 3; ++i) Append(id);
      Finalize(id);
      // Retried until it goes through: refused while the worker still has its cursor.
      for (;;) {
        std::string code, msg;
        if (pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) {
          movedWhileReading = !workerEnded.load();
          break;
        }
        ASSERT_EQ("AUDIO_TRANSFER_CURSORS_ACTIVE", code) << msg;
        std::this_thread::yield();
      }
    });
    go.store(true);
    app.join();
    worker.join();
    EXPECT_EQ(End::Finished, end) << "round " << round;
    EXPECT_EQ(3 * kChunk, read) << "round " << round;
    EXPECT_FALSE(movedWhileReading) << "round " << round;
    pa_release_buffer(off);
  }
}

TEST_F(LiveInputFixture, ASegmentDrivenWorkerSeesAReleaseOrAMoveRacingIt) {
  constexpr int kRounds = 100;
  for (int round = 0; round < kRounds; ++round) {
    const std::string id = LiveAudio();
    auto held = pa_get_live_entry(id);
    const int mode = round % 3;  // 0: release recording, 1: finish + release, 2: finish + move
    std::atomic<bool> go{false};
    int seen = 0;
    std::thread worker([&] {
      while (!go.load()) {
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        seen = pa_live_entry_input_state(held, id);
        if (seen != 0) return;
        std::this_thread::yield();
      }
    });
    std::string off;
    std::thread app([&] {
      while (!go.load()) {
      }
      Append(id);
      if (mode >= 1) Finalize(id);
      if (mode == 2) {
        std::string code, msg;
        EXPECT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
      } else {
        pa_release_buffer(id);
      }
    });
    go.store(true);
    app.join();
    worker.join();
    EXPECT_EQ(mode == 0 ? -1 : 1, seen) << "round " << round << " mode " << mode;
    if (!off.empty()) pa_release_buffer(off);
  }
}

TEST_F(LiveInputFixture, ATextReleaseWhileAWorkerLooksEndsIt) {
  constexpr int kRounds = 100;
  for (int round = 0; round < kRounds; ++round) {
    const std::string id = LiveText();
    auto held = txt_get_live_entry(id);
    std::atomic<bool> go{false};
    bool gone = false;
    std::thread worker([&] {
      while (!go.load()) {
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        try {
          so_live_text_input_done(held);
        } catch (const SoInputGoneError &) {
          gone = true;
          return;
        }
        std::this_thread::yield();
      }
    });
    std::thread app([&] {
      while (!go.load()) {
      }
      if (round % 2 == 1) {
        std::string err;
        txt_finalize_live(id, &err);
      }
      txt_release_buffer(id);
    });
    go.store(true);
    app.join();
    worker.join();
    EXPECT_TRUE(gone) << "round " << round;
  }
}

// A producer that holds the live entry (iOS mic and file ingest, a worker writing into its output)
// stops feeding it once its id is released or moved: the entry's unregistered_ flag (set under
// g_pa_mutex with the registry change) makes tryAppendSamples answer BUFFER_FINALIZED, as an
// append by id does. Races the release against appending producers and a reader's look (TSan).
TEST_F(LiveInputFixture, HeldProducersStopOnceTheIdIsReleased) {
  for (int round = 0; round < 20; ++round) {
    const std::string id = LiveAudio();
    auto entry = pa_get_live_entry(id);
    ASSERT_NE(entry, nullptr);
    const int cursor = entry->createCursorHandle();
    ASSERT_GE(cursor, 0);
    std::atomic<bool> go{false};
    std::atomic<int> refusedAfterRelease{0};
    std::atomic<bool> released{false};
    std::vector<std::thread> producers;
    for (int p = 0; p < 2; ++p) {
      producers.emplace_back([&, p] {
        std::vector<float> chunk(160, 0.1f);
        while (!go.load()) std::this_thread::yield();
        for (;;) {
          // One producer waits for room behind the cursor (backpressure), like a file ingest.
          const auto r = entry->tryAppendSamples(chunk.data(), chunk.size(), kRate,
                                                 PaLiveAppendOrigin::ingress(
                                                     PaLiveIngressSource::FileIngest),
                                                 /*backpressure=*/p == 1);
          if (r == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
            if (released.load()) refusedAfterRelease.fetch_add(1);
            return;
          }
        }
      });
    }
    std::thread reader([&] {
      std::vector<float> dst(kChunk);
      while (!go.load()) std::this_thread::yield();
      for (;;) {
        entry->drainCursorInto(cursor, dst.data(), kChunk);
        if (pa_live_entry_input_at_end(entry, entry->bufferId, cursor) < 0) return;
        std::this_thread::yield();
      }
    });
    go.store(true);
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 50 * round));
    released.store(true);
    ASSERT_TRUE(pa_release_buffer(id));
    for (auto &t : producers) t.join();
    reader.join();
    EXPECT_EQ(2, refusedAfterRelease.load());
    EXPECT_TRUE(entry->unregistered_.load());
    // Nothing more lands in a released id, whoever holds it.
    const int64_t before = entry->totalSamplesWritten.load();
    std::vector<float> more(10, 0.f);
    EXPECT_EQ(PaLiveEntry::AppendResult::BUFFER_FINALIZED,
              entry->tryAppendSamples(more.data(), more.size(), kRate,
                                      PaLiveAppendOrigin::ingress(PaLiveIngressSource::Mic)));
    EXPECT_EQ(before, entry->totalSamplesWritten.load());
    EXPECT_EQ(-1, pa_live_entry_input_state(entry, id));
    entry->releaseCursor(cursor);
  }
}

// A move unregisters the id the same way (finished buffer: the reader still reads to its end).
TEST_F(LiveInputFixture, MoveUnregistersTheHeldEntry) {
  const std::string id = LiveAudio();
  Append(id);
  Finalize(id);
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  EXPECT_FALSE(entry->unregistered_.load());
  std::string offlineId, code, msg;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &offlineId, &code, &msg)) << code << msg;
  EXPECT_TRUE(entry->unregistered_.load());
  EXPECT_EQ(1, pa_live_entry_input_state(entry, id));
  pa_release_buffer(offlineId);
}
