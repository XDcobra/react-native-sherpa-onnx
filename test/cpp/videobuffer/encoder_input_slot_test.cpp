#include "encode/InputSlotWait.h"

#include <cstdint>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {
/**
 * Models a byte-buffer encoder on a virtual clock: every dequeue try blocks
 * for 10 ms, buffers free up as output is collected.
 */
struct FakeInputEncoder {
  int64_t nowMs = 0;
  int64_t outputs = 0;
  int64_t outputsNeeded = 0;  // outputs to collect before a buffer is free
  int64_t outputEveryMs = 0;  // 0 = never produces output
  int64_t nextOutputMs = 0;
  bool collectFails = false;
  int tries = 0;

  bool Collect() {
    if (collectFails) return false;
    while (outputEveryMs > 0 && nextOutputMs <= nowMs) {
      ++outputs;
      nextOutputMs += outputEveryMs;
    }
    return true;
  }
  ssize_t TryDequeue() {
    ++tries;
    nowMs += 10;
    return outputs >= outputsNeeded ? 2 : -1;
  }
  ssize_t Run() {
    nextOutputMs = outputEveryMs;
    return AcquireEncoderInputSlot(
        [&] { return TryDequeue(); }, [&] { return Collect(); },
        [&] { return outputs; }, [&] { return nowMs * 1'000'000LL; },
        kEncoderInputStallNs);
  }
};
}  // namespace

// Normal path: one try, no draining.
TEST(EncoderInputSlot, FreeBufferTakesOneTry) {
  FakeInputEncoder e;
  EXPECT_EQ(e.Run(), 2);
  EXPECT_EQ(e.tries, 1);
}

// The encoder is busy for far longer than the old 30 ms but recovers.
TEST(EncoderInputSlot, BusyLongerThanOldTimeoutRecovers) {
  FakeInputEncoder e;
  e.outputsNeeded = 3;
  e.outputEveryMs = 200;
  EXPECT_EQ(e.Run(), 2);
  EXPECT_GT(e.nowMs, 30);
}

// A slow encoder that keeps producing is waited for beyond the stall time.
TEST(EncoderInputSlot, SlowButProgressingEncoderIsNotAStall) {
  FakeInputEncoder e;
  e.outputsNeeded = 40;
  e.outputEveryMs = 500;
  EXPECT_EQ(e.Run(), 2);
  EXPECT_GT(e.nowMs, 3000);
}

// Never recovers, never produces: fails after the stall, not forever.
TEST(EncoderInputSlot, StuckEncoderFailsWithinTheBoundedWait) {
  FakeInputEncoder e;
  e.outputsNeeded = 1;
  e.outputEveryMs = 0;
  EXPECT_EQ(e.Run(), -1);
  EXPECT_GE(e.nowMs, 3000);
  EXPECT_LT(e.nowMs, 3100);
}

TEST(EncoderInputSlot, DrainErrorStopsTheWait) {
  FakeInputEncoder e;
  e.outputsNeeded = 1;
  e.collectFails = true;
  EXPECT_EQ(e.Run(), -2);
}
