#include "preview/AudioDrain.h"

#include <algorithm>
#include <cstdint>

#include <gtest/gtest.h>

using sherpa_onnx::video::preview::AudioDrain;

namespace {

/**
 * A streaming output the way the platform counts it: a started output that has
 * nothing left to play counts one underrun per dry period. A stopped one plays
 * what it holds and then is silent without an underrun; a paused one holds.
 */
struct FakeTrack {
  bool started = false;
  bool draining = false;  // stopped: plays out what it holds
  bool dry = false;
  int64_t written = 0;
  int64_t head = 0;
  int64_t underruns = 0;

  void Write(int64_t n) { written += n; dry = false; }
  void EndOfStream() {
    started = false;
    draining = true;
  }
  void Flush() { started = false; draining = false; dry = false; written = 0; head = 0; }
  void Advance(int64_t frames) {
    if (!started && !draining) return;
    const int64_t play = std::min(frames, written - head);
    head += play;
    if (started && play < frames && !dry) {
      dry = true;
      ++underruns;
    }
  }
};

constexpr int64_t kRate = 48000;
constexpr int64_t kBuffer = kRate / 10;  // 100 ms queued in the output

/**
 * One loop of a clip whose sound ends before the picture is handled (the pump
 * runs every 5 ms): the feeder reported its end with `kBuffer` frames queued, the
 * player notices the end of the picture `lagMs` after the output has played all
 * of it, then seeks (flush).
 */
struct Loop {
  int64_t underruns = 0;
  int64_t playedBeforeSeek = 0;
};

Loop RunLoop(bool useDrain, int lagMs) {
  FakeTrack track;
  AudioDrain drain;
  track.Write(kBuffer);
  track.started = true;
  const bool fed = true;
  const int64_t stepFrames = kRate * 5 / 1000;
  const int64_t seekAt = kBuffer / stepFrames + lagMs / 5;
  for (int64_t step = 0; step < seekAt; ++step) {
    // The pump runs before the output plays its next 5 ms.
    if (useDrain && drain.ShouldEnd(fed, track.written)) track.EndOfStream();
    track.Advance(stepFrames);
  }
  Loop l;
  l.underruns = track.underruns;
  l.playedBeforeSeek = track.head;
  track.Flush();
  drain.Reset();
  return l;
}

}  // namespace

// The loop wrap (or end) of a clip: the picture ends some tens of ms after the
// sound. Left started, the output runs dry in between (one underrun per loop).
TEST(AudioDrain, EndingTheStreamWhenTheSoundIsWrittenCountsNoUnderrun) {
  for (int lag : {20, 100, 300}) {
    SCOPED_TRACE(lag);
    const Loop old = RunLoop(false, lag);
    EXPECT_EQ(old.underruns, 1) << "the model counts the dry output";
    const Loop fixed = RunLoop(true, lag);
    EXPECT_EQ(fixed.underruns, 0);
    EXPECT_EQ(fixed.playedBeforeSeek, kBuffer) << "the whole sound was still played";
  }
}

TEST(AudioDrain, WaitsForTheFeederToReportItsEnd) {
  AudioDrain d;
  // More may still be written: an output that caught up with the feeder is not the end.
  EXPECT_FALSE(d.ShouldEnd(false, 4800));
  EXPECT_FALSE(d.ended());
  EXPECT_TRUE(d.ShouldEnd(true, 4800));
  EXPECT_TRUE(d.ended());
}

TEST(AudioDrain, EndsOncePerRunAndResetsOnFlush) {
  AudioDrain d;
  EXPECT_TRUE(d.ShouldEnd(true, 100));
  EXPECT_FALSE(d.ShouldEnd(true, 100));
  d.Reset();
  EXPECT_FALSE(d.ended());
  EXPECT_FALSE(d.ShouldEnd(true, 0)) << "nothing written yet after the flush";
  EXPECT_TRUE(d.ShouldEnd(true, 100));
}
