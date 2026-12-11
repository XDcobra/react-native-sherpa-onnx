/**
 * Start-time overhead of buf_acquire_start (live audio in with cursor + live text out) against
 * today's starter sequence (pa_get_live_entry, pa_is_live_invalidated on a miss, state read,
 * createCursorHandle, txt_get_live_entry, state read). Documentation, not a gate: runs only
 * with SHERPA_HOST_BUFACCESS_BENCH=1 and prints the median ns per start of 5 alternating
 * repetitions after a warm-up. Build with -DCMAKE_BUILD_TYPE=Release (an unoptimised build says
 * nothing about the registry lookups) and quote the median of at least 3 runs of the test.
 *
 * Recorded (Release, median of 3 runs of this test, each the median of 5 repetitions): the
 * shared path costs about 1.65x today's sequence (a few tens of ns more per start: the lease
 * slots and the failure-free checks), which is noise next to creating an engine or a worker.
 */
#include "AudioRegistry.h"
#include "BufAccess.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace sherpaonnx::buf;

namespace {

bool BenchEnabled() {
  const char *v = std::getenv("SHERPA_HOST_BUFACCESS_BENCH");
  return v != nullptr && std::string(v) == "1";
}

template <typename F>
double NsPerOp(int rounds, F &&op) {
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < rounds; ++i) op();
  const auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(t1 - t0).count() / rounds;
}

double Median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

}  // namespace

TEST(BufAccessBench, AcquireStartVersusTodaysSequence) {
  if (!BenchEnabled()) GTEST_SKIP() << "set SHERPA_HOST_BUFACCESS_BENCH=1";
  std::string audio, text, code, msg, err;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &audio, &code, &msg));
  ASSERT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &text, &err));
  constexpr int kRounds = 1000000;
  constexpr int kReps = 5;
  constexpr StartCodes codes = SO_START_CODES("BENCH");
  const BufSpec specs[] = {
      {BufKind::LiveAudio, Role::In, Need::Recording, {16000, 1}, true},
      {BufKind::LiveText, Role::Out, Need::Recording},
  };
  const std::string ids[] = {audio, text};

  int sink = 0;
  auto sharedOp = [&] {
    StartLease lease;
    const SoError e = buf_acquire_start(codes, specs, ids, 2, &lease);
    sink += e ? 1 : lease.cursor(0);
  };
  auto todayOp = [&] {
    auto live = pa_get_live_entry(audio);
    if (!live) sink += pa_is_live_invalidated(audio) ? 1 : 2;
    if (live->state != PaLiveEntry::RECORDING || live->sampleRate != 16000) ++sink;
    auto out = txt_get_live_entry(text);
    if (!out || !txt_live_is_recording(out)) ++sink;
    const int cursor = live->createCursorHandle();
    sink += cursor;
    live->releaseCursor(cursor);
  };

  // Warm-up of both paths (caches, branch predictors, allocator), then kReps timed repetitions
  // that alternate which path goes first so a drift (frequency scaling, noisy neighbour) does
  // not favour one side. The median is the figure to quote.
  NsPerOp(kRounds / 10, sharedOp);
  NsPerOp(kRounds / 10, todayOp);
  std::vector<double> shared, today;
  for (int rep = 0; rep < kReps; ++rep) {
    if (rep % 2 == 0) {
      shared.push_back(NsPerOp(kRounds, sharedOp));
      today.push_back(NsPerOp(kRounds, todayOp));
    } else {
      today.push_back(NsPerOp(kRounds, todayOp));
      shared.push_back(NsPerOp(kRounds, sharedOp));
    }
  }
  std::printf("bufaccess bench: buf_acquire_start median %.1f ns/start, today's sequence median "
              "%.1f ns/start (%d reps x %d rounds, sink %d)\n",
              Median(shared), Median(today), kReps, kRounds, sink & 1);
  pa_release_buffer(audio);
  txt_release_buffer(text);
}

/**
 * Per-chunk cost of a streaming worker's drain (phase 5 decision on the pinned drain): today's
 * Android drain resolves the id on every chunk (jstring -> UTF-8 copy, approximated here by
 * building the std::string from a C string, plus the g_pa_mutex lookup); the pinned drain reads
 * the entry the worker holds. Two paths: a chunk with data (512 samples) and an idle round (a
 * drain that gives nothing plus the liveness look: today the id's state, after it the cursor's
 * at-end check). Same rules as above: SHERPA_HOST_BUFACCESS_BENCH=1, Release, median of 5
 * alternating repetitions after a warm-up; quote the median of at least 3 runs.
 *
 * Recorded (Release, median of 3 runs): a 512-sample chunk 65.1 ns by id, 42.7 ns pinned
 * (-34 %); an idle round 55.8 ns by id, 39.2 ns pinned (-30 %). On a device the id path also pays
 * the JNI string conversion, so the pinned drain the Android workers use is the cheaper one.
 */
TEST(BufAccessBench, PinnedDrainVersusIdDrain) {
  if (!BenchEnabled()) GTEST_SKIP() << "set SHERPA_HOST_BUFACCESS_BENCH=1";
  std::string audio, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 60.0, PaLiveSpoolOptions{}, false, 0, &audio, &code, &msg));
  std::vector<float> fill(16000 * 30, 0.25f);
  ASSERT_TRUE(pa_append_samples_to_live(audio, fill.data(), fill.size(), 16000, &code, &msg));
  auto entry = pa_get_live_entry(audio);
  ASSERT_TRUE(entry);
  const int cursor = entry->createCursorHandle();
  ASSERT_GE(cursor, 0);
  const std::string idCopy = audio;
  const char *idChars = idCopy.c_str();
  constexpr int kChunk = 512;
  constexpr int kRounds = 1000000;
  constexpr int kReps = 5;
  std::vector<float> dst(kChunk);
  const int64_t total = static_cast<int64_t>(fill.size());
  int64_t pos = 0;
  int sink = 0;
  auto rewind = [&] {
    pos += kChunk;
    if (pos + kChunk > total) pos = 0;
    entry->seekCursor(cursor, pos);
  };
  auto idDataOp = [&] {
    rewind();
    int copied = 0;
    std::string c, m;
    pa_drain_cursor_into(std::string(idChars), cursor, dst.data(), kChunk, &copied, &c, &m);
    sink += copied;
  };
  auto pinnedDataOp = [&] {
    rewind();
    int copied = 0;
    std::string c, m;
    pa_drain_entry_cursor_into(entry, cursor, dst.data(), kChunk, &copied, &c, &m);
    sink += copied;
  };
  // Idle: the cursor is at the end of what was written (the recording goes on).
  auto toEnd = [&] { entry->seekCursor(cursor, total); };
  auto idIdleOp = [&] {
    int copied = 0;
    std::string c, m;
    pa_drain_cursor_into(std::string(idChars), cursor, dst.data(), kChunk, &copied, &c, &m);
    auto live = pa_get_live_entry(std::string(idChars));
    sink += copied + (live && live->state == PaLiveEntry::FINISHED ? 1 : 0);
  };
  auto pinnedIdleOp = [&] {
    int copied = 0;
    std::string c, m;
    pa_drain_entry_cursor_into(entry, cursor, dst.data(), kChunk, &copied, &c, &m);
    sink += copied + pa_live_entry_input_at_end(entry, std::string(idChars), cursor);
  };

  auto measure = [&](auto &&a, auto &&b, auto &&prep, std::vector<double> *ra,
                     std::vector<double> *rb) {
    prep();
    NsPerOp(kRounds / 10, a);
    prep();
    NsPerOp(kRounds / 10, b);
    for (int rep = 0; rep < kReps; ++rep) {
      if (rep % 2 == 0) {
        prep();
        ra->push_back(NsPerOp(kRounds, a));
        prep();
        rb->push_back(NsPerOp(kRounds, b));
      } else {
        prep();
        rb->push_back(NsPerOp(kRounds, b));
        prep();
        ra->push_back(NsPerOp(kRounds, a));
      }
    }
  };
  std::vector<double> idData, pinData, idIdle, pinIdle;
  measure(idDataOp, pinnedDataOp, [] {}, &idData, &pinData);
  measure(idIdleOp, pinnedIdleOp, toEnd, &idIdle, &pinIdle);
  std::printf("drain bench: chunk %d: id drain median %.1f ns, pinned drain median %.1f ns; "
              "idle round: id drain + state median %.1f ns, pinned drain + at-end median %.1f ns "
              "(%d reps x %d rounds, sink %d)\n",
              kChunk, Median(idData), Median(pinData), Median(idIdle), Median(pinIdle), kReps,
              kRounds, sink & 1);
  entry->releaseCursor(cursor);
  entry.reset();
  pa_release_buffer(audio);
}
