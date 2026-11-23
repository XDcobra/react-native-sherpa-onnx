#include "encode/EosDrainWait.h"

#include <cstdint>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {
/**
 * Models an encoder's output queue on a virtual clock: every poll blocks for
 * 20 ms, a buffer comes every `outputEveryMs`, the end-of-stream buffer after
 * `frames` buffers. `outputEveryMs == 0` means it never produces.
 */
struct FakeFlushEncoder {
  int64_t nowMs = 0;
  int64_t frames = 0;
  int64_t outputEveryMs = 0;
  int64_t nextOutputMs = 0;
  int64_t delivered = 0;
  bool error = false;
  int polls = 0;

  EncoderPoll Poll() {
    ++polls;
    nowMs += 20;
    if (error) return EncoderPoll::Error;
    if (outputEveryMs > 0 && nextOutputMs <= nowMs) {
      nextOutputMs += outputEveryMs;
      if (delivered == frames) return EncoderPoll::Eos;
      ++delivered;
      return EncoderPoll::Progress;
    }
    return EncoderPoll::Idle;
  }
  EosDrain Run() {
    nextOutputMs = outputEveryMs;
    return DrainUntilEos([&] { return Poll(); },
                         [&] { return nowMs * 1'000'000LL; },
                         kEncoderInputStallNs);
  }
};

/** The previous loop: 64 iterations, then Ok whatever was collected. */
EosDrain CappedDrain(FakeFlushEncoder& e) {
  e.nextOutputMs = e.outputEveryMs;
  for (int i = 0; i < 64; ++i) {
    const EncoderPoll r = e.Poll();
    if (r == EncoderPoll::Eos) return EosDrain::Done;
    if (r == EncoderPoll::Error) break;
  }
  return EosDrain::Done;  // "Ok" with frames possibly missing
}
}  // namespace

// Fast path: the frames and the EOS arrive at once.
TEST(EncoderEosDrain, FastEncoderDeliversEverything) {
  FakeFlushEncoder e;
  e.frames = 5;
  e.outputEveryMs = 1;
  EXPECT_EQ(e.Run(), EosDrain::Done);
  EXPECT_EQ(e.delivered, 5);
}

// A slow encoder keeps producing for far more than the old 1.3 s.
TEST(EncoderEosDrain, SlowProducingEncoderDeliversAllFrames) {
  FakeFlushEncoder e;
  e.frames = 30;
  e.outputEveryMs = 250;  // about 7.5 s in total
  EXPECT_EQ(e.Run(), EosDrain::Done);
  EXPECT_EQ(e.delivered, 30);
  EXPECT_GT(e.nowMs, 7000);
}

// More buffered frames than the old 64 iterations allowed.
TEST(EncoderEosDrain, LongGopWithMoreThan64FramesDeliversAll) {
  FakeFlushEncoder e;
  e.frames = 200;
  e.outputEveryMs = 1;
  EXPECT_EQ(e.Run(), EosDrain::Done);
  EXPECT_EQ(e.delivered, 200);
}

// Stops producing without EOS: an error after the stall, not a quiet Ok.
TEST(EncoderEosDrain, EncoderThatStopsWithoutEosStalls) {
  FakeFlushEncoder e;
  e.frames = 1000;
  e.outputEveryMs = 0;
  EXPECT_EQ(e.Run(), EosDrain::Stalled);
  EXPECT_GE(e.nowMs, 3000);
  EXPECT_LT(e.nowMs, 3100);
}

TEST(EncoderEosDrain, StallCountsFromTheLastOutput) {
  FakeFlushEncoder e;
  e.frames = 1000;
  e.outputEveryMs = 100;
  // Produces for a while, then goes silent.
  int64_t silentFrom = 2000;
  EXPECT_EQ(DrainUntilEos(
                [&] {
                  if (e.nowMs >= silentFrom) {
                    e.nowMs += 20;
                    return EncoderPoll::Idle;
                  }
                  return e.Poll();
                },
                [&] { return e.nowMs * 1'000'000LL; }, kEncoderInputStallNs),
            EosDrain::Stalled);
  EXPECT_GE(e.nowMs, silentFrom + 3000);
}

TEST(EncoderEosDrain, HardErrorStopsTheWait) {
  FakeFlushEncoder e;
  e.error = true;
  EXPECT_EQ(e.Run(), EosDrain::Error);
  EXPECT_EQ(e.polls, 1);
}

// The old capped loop: documents why it was wrong (reports Done, frames lost).
TEST(EncoderEosDrain, OldCappedLoopLosesFramesSilently) {
  FakeFlushEncoder e;
  e.frames = 30;
  e.outputEveryMs = 250;
  EXPECT_EQ(CappedDrain(e), EosDrain::Done);
  EXPECT_LT(e.delivered, 30);
}
