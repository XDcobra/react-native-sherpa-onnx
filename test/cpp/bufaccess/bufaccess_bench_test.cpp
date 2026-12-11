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
