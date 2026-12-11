/**
 * Start-time overhead of buf_acquire_start (live audio in with cursor + live text out) against
 * today's starter sequence (pa_get_live_entry, pa_is_live_invalidated on a miss, state read,
 * createCursorHandle, txt_get_live_entry, state read). Documentation, not a gate: runs only
 * with SHERPA_HOST_BUFACCESS_BENCH=1 (use a Release build) and prints ns per start.
 */
#include "AudioRegistry.h"
#include "BufAccess.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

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

}  // namespace

TEST(BufAccessBench, AcquireStartVersusTodaysSequence) {
  if (!BenchEnabled()) GTEST_SKIP() << "set SHERPA_HOST_BUFACCESS_BENCH=1";
  std::string audio, text, code, msg, err;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &audio, &code, &msg));
  ASSERT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &text, &err));
  constexpr int kRounds = 1000000;
  constexpr StartCodes codes = SO_START_CODES("BENCH");
  const BufSpec specs[] = {
      {BufKind::LiveAudio, Role::In, Need::Recording, {16000, 1}, true},
      {BufKind::LiveText, Role::Out, Need::Recording},
  };
  const std::string ids[] = {audio, text};

  int sink = 0;
  const double shared = NsPerOp(kRounds, [&] {
    StartLease lease;
    const SoError e = buf_acquire_start(codes, specs, ids, 2, &lease);
    sink += e ? 1 : lease.cursor(0);
  });
  const double today = NsPerOp(kRounds, [&] {
    auto live = pa_get_live_entry(audio);
    if (!live) sink += pa_is_live_invalidated(audio) ? 1 : 2;
    if (live->state != PaLiveEntry::RECORDING || live->sampleRate != 16000) ++sink;
    auto out = txt_get_live_entry(text);
    if (!out || !txt_live_is_recording(out)) ++sink;
    const int cursor = live->createCursorHandle();
    sink += cursor;
    live->releaseCursor(cursor);
  });
  std::printf("bufaccess bench: buf_acquire_start %.1f ns/start, today's sequence %.1f ns/start "
              "(%d rounds, sink %d)\n",
              shared, today, kRounds, sink & 1);
  pa_release_buffer(audio);
  txt_release_buffer(text);
}
