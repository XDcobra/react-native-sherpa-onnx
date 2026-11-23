#include <gtest/gtest.h>

#include "decode/EosSlotWait.h"

using namespace sherpa_onnx::video;

namespace {
// A decoder whose input slot frees after `outputsNeeded` outputs, one output
// every `outputEveryMs` of fake time; each tryDequeue costs 10 ms.
struct FakeDecoder {
  int outputsNeeded = 0;
  int64_t outputEveryMs = 0;  // 0: never produces
  int64_t nowMs = 0;
  int64_t nextOutputMs = 0;
  int outputs = 0;
  void Collect() {
    if (outputEveryMs > 0 && nowMs >= nextOutputMs) {
      ++outputs;
      nextOutputMs = nowMs + outputEveryMs;
    }
  }
  ssize_t TryDequeue() {
    nowMs += 10;
    return outputs >= outputsNeeded ? 3 : -1;
  }
  ssize_t Run() {
    nextOutputMs = outputEveryMs;
    return WaitForEosSlot([&] { Collect(); }, [&] { return TryDequeue(); },
                          [&] { return outputs; },
                          [&] { return nowMs * 1'000'000LL; },
                          kEosSlotStallNs);
  }
};
}  // namespace

// A slow but healthy decoder (a frame every 400 ms, 20 frames queued ahead =
// 8 s before the slot frees) must not fail the end of the stream; the old
// fixed 100 tries gave up after about a second.
TEST(EosSlotWait, SlowHealthyDecoderStillGetsItsSlot) {
  FakeDecoder d;
  d.outputsNeeded = 20;
  d.outputEveryMs = 400;
  EXPECT_EQ(d.Run(), 3);
  EXPECT_GT(d.nowMs, 1000);
}

TEST(EosSlotWait, ImmediateSlot) {
  FakeDecoder d;
  d.outputsNeeded = 0;
  EXPECT_EQ(d.Run(), 3);
}

TEST(EosSlotWait, StuckDecoderFailsAfterTheStall) {
  FakeDecoder d;
  d.outputsNeeded = 1;
  d.outputEveryMs = 0;
  EXPECT_EQ(d.Run(), -1);
  EXPECT_GE(d.nowMs, 3000);
  EXPECT_LT(d.nowMs, 3100);
}
