/**
 * A cursor read on a live buffer with a spool behind the ring decides between the ring and the
 * spool from the sample count, and the producer can run between that decision and the read:
 *  - an append that overruns the reader meanwhile must not make the ring read skip samples the
 *    spool still has (4000 of a 20000-sample append into a 16000-sample ring were lost);
 *  - a sample the ring already counts must already be in the spool, or the spool read finds
 *    nothing for a sample that is retained and reports AUDIO_CURSOR_LAG_EXCEEDED.
 * The stress tests read flat out against producers that overrun the ring; a read must be the
 * contiguous continuation of the stream, drain and peek alike. Build with
 * -DBUFACCESS_SANITIZE=thread for the data races.
 */
#include "AudioRegistry.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <filesystem>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kRate = 16000;
constexpr int64_t kRing = kRate;

class LiveCursorRaceFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("live_race_" + std::to_string(::getpid()));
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

  std::string LiveWithSpool() {
    PaLiveSpoolOptions spool;
    spool.path = (dir_ / ("spool_" + std::to_string(++spools_) + ".wav")).string();
    spool.temporary = true;
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(kRate, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
    return id;
  }

  fs::path dir_;
  int spools_ = 0;
};

std::vector<float> Ramp(int64_t first, int n) {
  std::vector<float> out(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) out[static_cast<size_t>(i)] = static_cast<float>(first + i);
  return out;
}

struct ReadOutcome {
  int64_t read = 0;
  bool inOrder = true;
  bool lagError = false;
};

// Reads flat out (drain, with a peek that must agree with the drain after it) until `total`
// samples are read or the producer is done and the cursor is at the end.
ReadOutcome ReadAll(const std::shared_ptr<PaLiveEntry> &entry, int cursor, int64_t total,
                    const std::atomic<bool> &producerDone, int step) {
  ReadOutcome out;
  std::vector<float> dst(static_cast<size_t>(step));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  bool peek = false;
  while (out.read < total && std::chrono::steady_clock::now() < deadline) {
    try {
      if (peek) {
        const auto p = entry->peekCursor(cursor, step);
        for (size_t i = 0; i < p.size(); ++i) {
          if (p[i] != static_cast<float>(out.read + static_cast<int64_t>(i))) out.inOrder = false;
        }
      }
      peek = !peek;
      const int n = entry->drainCursorInto(cursor, dst.data(), step);
      for (int i = 0; i < n; ++i) {
        if (dst[static_cast<size_t>(i)] != static_cast<float>(out.read + i)) out.inOrder = false;
      }
      out.read += n;
      if (n == 0 && producerDone.load()) {
        if (entry->totalSamplesWritten.load() <= out.read) break;
      }
    } catch (const std::exception &) {
      out.lagError = true;
      break;
    }
  }
  return out;
}

// The producer runs ahead of the reader by more than the ring in one append: the reader that
// was inside the ring when it decided is behind it when it reads. Nothing is lost.
TEST_F(LiveCursorRaceFixture, AppendOverrunningTheReaderLosesNothing) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);

  constexpr int kChunk = 20000;  // longer than the ring
  constexpr int kChunks = 400;
  std::atomic<bool> producerDone{false};
  std::thread producer([&] {
    for (int c = 0; c < kChunks; ++c) {
      auto chunk = Ramp(static_cast<int64_t>(c) * kChunk, kChunk);
      entry->tryAppendSamples(chunk.data(), chunk.size(), kRate,
                              PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest),
                              false);
    }
    producerDone.store(true);
  });
  // Small reads keep the reader close behind the producer, at the ring boundary.
  const ReadOutcome r = ReadAll(entry, cursor, static_cast<int64_t>(kChunk) * kChunks,
                                producerDone, 700);
  producer.join();
  EXPECT_FALSE(r.lagError);
  EXPECT_TRUE(r.inOrder);
  EXPECT_EQ(static_cast<int64_t>(kChunk) * kChunks, r.read);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

// Small appends, the reader at the head of the stream: a read the ring has just evicted goes
// to the spool, and the spool must already count what the ring counts.
TEST_F(LiveCursorRaceFixture, ReaderNeverSeesALagForRetainedSamples) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);

  constexpr int kChunk = 15000;  // just under the ring: one append evicts a few samples
  constexpr int kChunks = 600;
  std::atomic<bool> producerDone{false};
  std::thread producer([&] {
    for (int c = 0; c < kChunks; ++c) {
      auto chunk = Ramp(static_cast<int64_t>(c) * kChunk, kChunk);
      entry->tryAppendSamples(chunk.data(), chunk.size(), kRate,
                              PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest),
                              false);
    }
    producerDone.store(true);
  });
  const ReadOutcome r = ReadAll(entry, cursor, static_cast<int64_t>(kChunk) * kChunks,
                                producerDone, 14000);
  producer.join();
  EXPECT_FALSE(r.lagError);
  EXPECT_TRUE(r.inOrder);
  EXPECT_EQ(static_cast<int64_t>(kChunk) * kChunks, r.read);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

// Single-threaded: a cursor behind a 20000-sample append reads all of it (spool path) and a
// peek shows the same samples without moving the cursor.
TEST_F(LiveCursorRaceFixture, CursorBehindTheRingReadsFromTheSpool) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);
  auto chunk = Ramp(0, 20000);
  entry->tryAppendSamples(chunk.data(), chunk.size(), kRate,
                          PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), false);
  const auto peeked = entry->peekCursor(cursor, 20000);
  ASSERT_EQ(20000u, peeked.size());
  EXPECT_EQ(0.0f, peeked.front());
  EXPECT_EQ(19999.0f, peeked.back());
  int64_t read = 0;
  std::vector<float> dst(3000);
  for (;;) {
    const int n = entry->drainCursorInto(cursor, dst.data(), 3000);
    if (n == 0) break;
    for (int i = 0; i < n; ++i) ASSERT_EQ(static_cast<float>(read + i), dst[static_cast<size_t>(i)]);
    read += n;
  }
  EXPECT_EQ(20000, read);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

}  // namespace
