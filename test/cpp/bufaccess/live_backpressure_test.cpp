/**
 * Producer backpressure on a live audio buffer (file ingest with backpressure 'block'): an
 * append that waits for room stays behind the slowest cursor (a player, a pipeline), so the
 * ring never evicts what a reader has still to read; an append longer than the ring does not
 * hang; a cancel, a closed cursor or a release ends the wait. The waiting append by id
 * (pa_append_samples_to_live_waiting) is what the Android ingest calls; iOS calls the entry.
 * Build with -DBUFACCESS_SANITIZE=thread for the producer/reader races.
 */
#include "AudioRegistry.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kRate = 16000;
// pa_create_live with windowSec 1.0: the ring holds one second.
constexpr int64_t kRing = kRate;

class LiveBackpressureFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("live_bp_" + std::to_string(::getpid()));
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

  // A one-second ring with a temporary spool, as a file ingest sets it up.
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

// Sample i of the stream has the value i (exact in a float for these lengths).
std::vector<float> Ramp(int64_t first, int n) {
  std::vector<float> out(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) out[static_cast<size_t>(i)] = static_cast<float>(first + i);
  return out;
}

bool WaitUntil(const std::function<bool()> &cond, int maxMs) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
  while (!cond()) {
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// The device symptom: with a reader on the buffer, a waiting producer fills the ring and then
// waits; it goes on only as the reader reads, and never gets more than the ring ahead of it.
// The reader gets every sample in order from the ring (nothing needs the spool).
TEST_F(LiveBackpressureFixture, WaitingAppendStaysBehindTheReader) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);

  constexpr int kChunk = 4000;
  constexpr int kChunks = 20;  // five rings
  std::atomic<bool> abort{false};
  std::atomic<bool> producerDone{false};
  std::atomic<bool> producerOk{true};
  std::thread producer([&] {
    for (int c = 0; c < kChunks; ++c) {
      auto chunk = Ramp(static_cast<int64_t>(c) * kChunk, kChunk);
      std::string code, msg;
      bool cancelled = false;
      if (!pa_append_samples_to_live_waiting(
              id, chunk.data(), chunk.size(), kRate,
              PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), &abort, &cancelled,
              &code, &msg)) {
        producerOk.store(false);
        break;
      }
    }
    producerDone.store(true);
  });

  // The reader has read nothing: the producer stops once the ring is full.
  ASSERT_TRUE(WaitUntil([&] { return entry->totalSamplesWritten.load() >= kRing; }, 5000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(kRing, entry->totalSamplesWritten.load());
  EXPECT_FALSE(producerDone.load());

  // Read in small steps: the producer follows, never more than the ring ahead.
  std::vector<float> dst(1000);
  int64_t read = 0;
  bool inOrder = true;
  int64_t maxLead = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (read < static_cast<int64_t>(kChunk) * kChunks &&
         std::chrono::steady_clock::now() < deadline) {
    maxLead = std::max(maxLead, entry->totalSamplesWritten.load() - read);
    const int n = entry->drainCursorInto(cursor, dst.data(), static_cast<int>(dst.size()));
    for (int i = 0; i < n; ++i) {
      if (dst[static_cast<size_t>(i)] != static_cast<float>(read + i)) inOrder = false;
    }
    read += n;
    if (n == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  producer.join();
  EXPECT_TRUE(producerOk.load());
  EXPECT_EQ(static_cast<int64_t>(kChunk) * kChunks, read);
  EXPECT_TRUE(inOrder);
  EXPECT_LE(maxLead, kRing);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

// Without backpressure ('none') the producer runs ahead of the same reader; the spool keeps
// what the ring evicted, and the reader still reads it all in order.
TEST_F(LiveBackpressureFixture, PlainAppendRunsAheadOfTheReader) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);
  constexpr int64_t kTotal = 5 * kRing;
  auto all = Ramp(0, static_cast<int>(kTotal));
  std::string code, msg;
  ASSERT_TRUE(pa_append_samples_to_live(id, all.data(), all.size(), kRate, &code, &msg)) << msg;
  EXPECT_EQ(kTotal, entry->totalSamplesWritten.load());

  std::vector<float> dst(4096);
  int64_t read = 0;
  bool inOrder = true;
  for (;;) {
    const int n = entry->drainCursorInto(cursor, dst.data(), static_cast<int>(dst.size()));
    if (n == 0) break;
    for (int i = 0; i < n; ++i) {
      if (dst[static_cast<size_t>(i)] != static_cast<float>(read + i)) inOrder = false;
    }
    read += n;
  }
  EXPECT_EQ(kTotal, read);
  EXPECT_TRUE(inOrder);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

// An append longer than the ring could never have room behind a reader at once: it goes in
// ring-sized parts, each behind the reader, instead of waiting forever (an 8 kHz buffer gets
// 8192-frame ingest chunks). The reader still gets every sample in order from the ring.
TEST_F(LiveBackpressureFixture, WaitingAppendLongerThanTheRingDoesNotHang) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);

  constexpr int kBig = static_cast<int>(kRing) + kRing / 4;
  std::atomic<int> appended{0};
  std::atomic<bool> producerOk{true};
  std::thread producer([&] {
    for (int c = 0; c < 3; ++c) {
      auto chunk = Ramp(static_cast<int64_t>(c) * kBig, kBig);
      std::string code, msg;
      bool cancelled = false;
      if (!pa_append_samples_to_live_waiting(
              id, chunk.data(), chunk.size(), kRate,
              PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), nullptr, &cancelled,
              &code, &msg)) {
        producerOk.store(false);
        return;
      }
      appended.fetch_add(1);
    }
  });

  // The reader has read nothing: the first chunk stops after its first ring-sized part.
  ASSERT_TRUE(WaitUntil([&] { return entry->totalSamplesWritten.load() >= kRing; }, 5000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(kRing, entry->totalSamplesWritten.load());
  EXPECT_EQ(0, appended.load());

  std::vector<float> dst(2048);
  int64_t read = 0;
  bool inOrder = true;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  int64_t maxLead = 0;
  while (read < 3LL * kBig && std::chrono::steady_clock::now() < deadline) {
    maxLead = std::max(maxLead, entry->totalSamplesWritten.load() - read);
    const int n = entry->drainCursorInto(cursor, dst.data(), static_cast<int>(dst.size()));
    for (int i = 0; i < n; ++i) {
      if (dst[static_cast<size_t>(i)] != static_cast<float>(read + i)) inOrder = false;
    }
    read += n;
    if (n == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  producer.join();
  EXPECT_TRUE(producerOk.load());
  EXPECT_EQ(3, appended.load());
  EXPECT_EQ(3LL * kBig, read);
  EXPECT_TRUE(inOrder);
  EXPECT_LE(maxLead, kRing);
  entry->releaseCursor(cursor);
  EXPECT_TRUE(pa_release_buffer(id));
}

// A reader that stopped (a paused player) keeps the producer waiting: a cancel ends the wait
// at once and appends nothing; closing the reader's cursor frees the producer.
TEST_F(LiveBackpressureFixture, CancelOrClosedCursorEndsTheWait) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);
  auto full = Ramp(0, static_cast<int>(kRing));
  std::string code, msg;
  ASSERT_TRUE(pa_append_samples_to_live(id, full.data(), full.size(), kRate, &code, &msg));

  std::atomic<bool> abort{false};
  std::atomic<int> outcome{-1};  // 0 appended, 1 cancelled, 2 failed
  std::string waitCode;
  std::thread waiter([&] {
    auto chunk = Ramp(kRing, 1600);
    std::string c, m;
    bool cancelled = false;
    const bool ok = pa_append_samples_to_live_waiting(
        id, chunk.data(), chunk.size(), kRate,
        PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), &abort, &cancelled, &c, &m);
    waitCode = c;
    outcome.store(ok ? 0 : (cancelled ? 1 : 2));
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(-1, outcome.load());
  abort.store(true);
  ASSERT_TRUE(WaitUntil([&] { return outcome.load() != -1; }, 2000));
  waiter.join();
  EXPECT_EQ(1, outcome.load());
  EXPECT_EQ("AUDIO_APPEND_CANCELLED", waitCode);
  EXPECT_EQ(kRing, entry->totalSamplesWritten.load());

  outcome.store(-1);
  std::thread second([&] {
    auto chunk = Ramp(kRing, 1600);
    std::string c, m;
    bool cancelled = false;
    const bool ok = pa_append_samples_to_live_waiting(
        id, chunk.data(), chunk.size(), kRate,
        PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), nullptr, &cancelled, &c, &m);
    outcome.store(ok ? 0 : (cancelled ? 1 : 2));
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(-1, outcome.load());
  entry->releaseCursor(cursor);
  ASSERT_TRUE(WaitUntil([&] { return outcome.load() != -1; }, 2000));
  second.join();
  EXPECT_EQ(0, outcome.load());
  EXPECT_EQ(kRing + 1600, entry->totalSamplesWritten.load());
  EXPECT_TRUE(pa_release_buffer(id));
}

// Releasing the buffer ends a wait behind a reader that stopped: the append fails (the ingest
// stops feeding the buffer), it is not reported as a cancel, and nothing lands in it.
TEST_F(LiveBackpressureFixture, ReleaseEndsTheWait) {
  for (int round = 0; round < 10; ++round) {
    const std::string id = LiveWithSpool();
    auto entry = pa_get_live_entry(id);
    ASSERT_NE(entry, nullptr);
    const int cursor = entry->createCursorHandle();
    ASSERT_GE(cursor, 0);
    auto full = Ramp(0, static_cast<int>(kRing));
    std::string code, msg;
    ASSERT_TRUE(pa_append_samples_to_live(id, full.data(), full.size(), kRate, &code, &msg));

    std::atomic<int> outcome{-1};
    std::thread waiter([&] {
      auto chunk = Ramp(kRing, 1600);
      std::string c, m;
      bool cancelled = false;
      const bool ok = pa_append_samples_to_live_waiting(
          id, chunk.data(), chunk.size(), kRate,
          PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), nullptr, &cancelled, &c,
          &m);
      outcome.store(ok ? 0 : (cancelled ? 1 : 2));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(5 + 3 * round));
    ASSERT_TRUE(pa_release_buffer(id));
    ASSERT_TRUE(WaitUntil([&] { return outcome.load() != -1; }, 2000));
    waiter.join();
    EXPECT_EQ(2, outcome.load()) << "round " << round;
    EXPECT_EQ(kRing, entry->totalSamplesWritten.load());
    entry->releaseCursor(cursor);
  }
}

// Two producers that both see room for their append must not both write it: with the
// reader at the start of the stream, ten thousand samples each do not both fit the ring.
TEST_F(LiveBackpressureFixture, TwoWaitingProducersNeverOverrunTheSlowestReader) {
  constexpr int kPart = 10000;  // two of them are more than the ring
  int overruns = 0;
  for (int iter = 0; iter < 150; ++iter) {
    const std::string id = LiveWithSpool();
    auto entry = pa_get_live_entry(id);
    ASSERT_NE(entry, nullptr);
    const int cursor = entry->createCursorHandle();
    ASSERT_GE(cursor, 0);
    std::atomic<bool> go{false};
    std::atomic<bool> abort{false};
    auto produce = [&] {
      auto chunk = Ramp(0, kPart);
      while (!go.load()) {
      }
      entry->tryAppendSamples(chunk.data(), chunk.size(), kRate,
                              PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), true,
                              &abort);
    };
    std::thread a(produce), b(produce);
    go.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    if (entry->totalSamplesWritten.load() > kRing) ++overruns;
    abort.store(true);
    a.join();
    b.join();
    entry->releaseCursor(cursor);
    EXPECT_TRUE(pa_release_buffer(id));
  }
  EXPECT_EQ(0, overruns);
}

// An append longer than the ring that a cancel ends between two parts reports the samples of
// the parts that went in, so the caller's count and the frames-appended events stay right.
TEST_F(LiveBackpressureFixture, EndedEarlyAppendReportsWhatWasWritten) {
  const std::string id = LiveWithSpool();
  auto entry = pa_get_live_entry(id);
  ASSERT_NE(entry, nullptr);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);
  auto chunk = Ramp(0, static_cast<int>(kRing) * 5 / 2);
  std::atomic<bool> abort{false};
  size_t written = 12345;
  PaLiveEntry::AppendResult result = PaLiveEntry::AppendResult::APPENDED;
  std::thread producer([&] {
    result = entry->tryAppendSamples(
        chunk.data(), chunk.size(), kRate,
        PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest), true, &abort, &written);
  });
  // The first ring-sized part goes in, the second waits behind the reader.
  ASSERT_TRUE(WaitUntil([&] { return entry->totalSamplesWritten.load() >= kRing; }, 5000));
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  abort.store(true);
  producer.join();
  EXPECT_EQ(PaLiveEntry::AppendResult::CANCELLED, result);
  EXPECT_EQ(static_cast<size_t>(kRing), written);
  EXPECT_EQ(kRing, entry->totalSamplesWritten.load());

  // A complete append reports all of it, a refused one nothing.
  auto small = Ramp(0, 100);
  const int c2 = entry->createCursorHandle();
  entry->releaseCursor(cursor);
  entry->releaseCursor(c2);
  EXPECT_EQ(PaLiveEntry::AppendResult::APPENDED,
            entry->tryAppendSamples(small.data(), small.size(), kRate,
                                    PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest),
                                    false, nullptr, &written));
  EXPECT_EQ(100u, written);
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_EQ(PaLiveEntry::AppendResult::BUFFER_FINALIZED,
            entry->tryAppendSamples(small.data(), small.size(), kRate,
                                    PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest),
                                    false, nullptr, &written));
  EXPECT_EQ(0u, written);
}

}  // namespace
