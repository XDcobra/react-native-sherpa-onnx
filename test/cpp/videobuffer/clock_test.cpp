#include "preview/PlaybackClock.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video::preview;

TEST(Clock, PauseFlushSegmentReset) {
  MonotonicClock c;
  c.SetNowNsForTest(1'000'000'000);
  c.SetRate(1, 0);
  c.SetNowNsForTest(1'100'000'000);
  EXPECT_NEAR(c.NowMediaUs(), 100000, 1);
  c.SetRate(0, 100000);
  c.SetNowNsForTest(2'000'000'000);
  EXPECT_EQ(c.NowMediaUs(), 100000);
}

TEST(Clock, HeadThenTimestamp) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0);
  e.framesWritten = 4800;
  e.OnHead(2400);
  int64_t corr = 0;
  int64_t m = e.Media(0, &corr);
  EXPECT_GT(m, 0);
  e.OnTimestamp(2400, 2'000'000'000);
  m = e.Media(2'000'000'000, &corr);
  EXPECT_NEAR(m, 50000, 1);
}

TEST(Clock, NeverAheadOfWritten) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0);
  e.framesWritten = 480;
  e.OnTimestamp(48000, 1);
  bool snapped = false;
  int64_t cand = e.Media(1);
  int64_t g = e.ApplyGuards(cand, 1, &snapped);
  EXPECT_LE(g, 10000);
}

TEST(Clock, SlewVsSnap) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0);
  e.framesWritten = 480000;
  e.lastMediaUs = 0;
  bool snapped = false;
  int64_t g = e.ApplyGuards(4000, 0, &snapped);
  EXPECT_FALSE(snapped);
  EXPECT_EQ(g, 4000);
  g = e.ApplyGuards(200000, 0, &snapped);
  EXPECT_TRUE(snapped);
}

TEST(Clock, MonotonicWhilePlaying) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0);
  e.framesWritten = 48000;
  e.lastMediaUs = 1000;
  bool snapped = false;
  int64_t g = e.ApplyGuards(500, 0, &snapped);
  EXPECT_GE(g, 1000);
}

TEST(Clock, PlayElapsedBeforeHeadMoves) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 1'000'000'000);
  e.framesWritten = 48000;
  int64_t m = e.Media(1'400'000'000);
  EXPECT_NEAR(m, 400000, 1);
  EXPECT_STREQ(e.lastSource, "play");
}

TEST(Clock, StaleTimestampDoesNotFreezeClock) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 1'000'000'000);
  e.framesWritten = 48000;
  e.OnTimestamp(0, 1'250'000'000);
  int64_t m = e.Media(1'250'000'000);
  EXPECT_NEAR(m, 250000, 1);
  EXPECT_STREQ(e.lastSource, "play");
}

TEST(Clock, PlayElapsedCappedByWritten) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 1'000'000'000);
  e.framesWritten = 4800;
  bool snapped = false;
  int64_t cand = e.Media(1'400'000'000);
  int64_t g = e.ApplyGuards(cand, 1'400'000'000, &snapped);
  EXPECT_LE(g, 100000);
}

// --- the audio master clock against an output that starts late and runs slow -----
//
// A simulated output: it plays its first frame `startupSec` after the play command
// and its sample clock runs off the monotonic clock by `ppm`. It reports
// `(framePosition, nanoTime)` like AudioTrack.getTimestamp. What the picture is
// timed from must be what the output has played, not the wall clock since play.
namespace {

struct SimulatedOutput {
  int rate = 48000;
  double startupSec = 0.12;
  double ppm = -80;

  int64_t FramesPlayedAt(double sec) const {
    const double t = sec - startupSec;
    return t <= 0 ? 0 : static_cast<int64_t>(t * rate * (1.0 + ppm * 1e-6));
  }
  double HeardUs(double sec) const {
    return static_cast<double>(FramesPlayedAt(sec)) * 1e6 / rate;
  }
};

enum class Report { Timestamp, HeadOnly };

/** Largest |clock - heard| after the first second, whether the clock ever moved back, in us. */
double WorstClockErrorUs(double seconds, const SimulatedOutput& out, double stepSec,
                         Report report, bool* monotonic = nullptr) {
  AudioClockEstimator est;
  est.sampleRate = out.rate;
  est.rate = 1;
  est.ResetSegment(0, 0, 0);
  double worst = 0;
  int64_t prev = 0;
  if (monotonic) *monotonic = true;
  for (double t = stepSec; t < seconds; t += stepSec) {
    const int64_t nowNs = static_cast<int64_t>(t * 1e9);
    if (report == Report::Timestamp) {
      est.OnTimestamp(out.FramesPlayedAt(t), nowNs);
    } else {
      // A head position that moves in 10 ms steps, no timestamps.
      est.OnHead(out.FramesPlayedAt(std::floor(t * 100) / 100));
    }
    est.framesWritten = out.FramesPlayedAt(t) + out.rate / 2;
    bool snapped = false;
    const int64_t clockUs = est.ApplyGuards(est.Media(nowNs), nowNs, &snapped);
    if (monotonic && clockUs < prev) *monotonic = false;
    prev = clockUs;
    if (t > 1.0) {
      worst = std::max(worst, std::abs(static_cast<double>(clockUs) - out.HeardUs(t)));
    }
  }
  return worst;
}

}  // namespace

// The wall clock since the play command was a floor under the output's position: it
// lifted the clock above what is heard by the output's start-up latency (and drift).
TEST(AudioClockDrift, TheClockFollowsTheOutputsTimestampsOverTenMinutes) {
  const SimulatedOutput out;
  const double oneFrameUs = 1e6 / 30;
  for (double step : {0.005, 0.007, 0.008}) {
    bool mono = true;
    EXPECT_LT(WorstClockErrorUs(600, out, step, Report::Timestamp, &mono), oneFrameUs)
        << "pump step " << step;
    EXPECT_TRUE(mono);
  }
}

TEST(AudioClockDrift, TheClockFollowsAHeadOnlyOutput) {
  const SimulatedOutput out;
  // The head moves in 10 ms steps: within one frame of the sound.
  EXPECT_LT(WorstClockErrorUs(120, out, 0.005, Report::HeadOnly), 1e6 / 30);
}

// Before the output plays anything the clock waits at the segment's start; the wall
// clock since play only takes over after the grace (an output that never reports must
// not freeze it); the output takes over as soon as it has played a frame.
TEST(AudioClockDrift, TheWallFloorOnlyCoversAnOutputThatDoesNotReport) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 1'000'000'000);
  e.framesWritten = 48000;
  EXPECT_EQ(e.Media(1'100'000'000), 0);  // waiting for the first frame
  EXPECT_NEAR(e.Media(1'300'000'000), 300000, 1);
  EXPECT_STREQ(e.lastSource, "play");
  // The output has played 2400 frames (50 ms) and reports it 300 ms after the play
  // command: the sound is 50 ms in, not 300.
  e.OnTimestamp(2400, 1'300'000'000);
  EXPECT_NEAR(e.Media(1'300'000'000), 50000, 1);
  EXPECT_STREQ(e.lastSource, "ts");
  EXPECT_NEAR(e.Media(1'500'000'000), 250000, 1);
}

// The output stops taking audio (an underrun): the clock may not run on past what
// was written.
TEST(AudioClockDrift, AnUnderrunDoesNotRunTheClockPastTheWrittenSound) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 0);
  e.OnTimestamp(24000, 500'000'000);
  e.framesWritten = 24000 + 2400;  // 50 ms ahead of what was played, then nothing more
  int64_t clockUs = 0;
  bool snapped = false;
  for (int64_t ns = 500'000'000; ns <= 2'500'000'000; ns += 5'000'000) {
    clockUs = e.ApplyGuards(e.Media(ns), ns, &snapped);
  }
  EXPECT_LE(clockUs, 550000);
}

// A pump slower than the old 5 ms per call step: the guarded clock keeps up with a
// candidate that advances in real time.
TEST(AudioClockDrift, ApplyGuardsKeepsUpWithASlowPump) {
  for (int64_t stepMs : {8, 12, 20}) {
    AudioClockEstimator e;
    e.sampleRate = 48000;
    e.rate = 1;
    e.ResetSegment(0, 0, 0);
    e.framesWritten = 48000LL * 60;
    int64_t worst = 0;
    for (int64_t i = 1; i <= 2000; ++i) {
      const int64_t nowNs = i * stepMs * 1'000'000;
      const int64_t candidate = i * stepMs * 1000;
      bool snapped = false;
      const int64_t guarded = e.ApplyGuards(candidate, nowNs, &snapped);
      worst = std::max<int64_t>(worst, candidate - guarded);
    }
    EXPECT_LT(worst, 10000) << "pump step " << stepMs << " ms";
  }
}

// A small offset is still closed gradually (no jump), faster than real time.
TEST(AudioClockDrift, ApplyGuardsStillClosesAnOffsetGradually) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 0);
  e.framesWritten = 48000LL * 60;
  bool snapped = false;
  int64_t nowNs = 0;
  int64_t candidate = 60000;  // 60 ms ahead of the clock, below the snap
  int64_t guarded = e.ApplyGuards(candidate, nowNs, &snapped);
  const int64_t first = guarded;
  nowNs += 5'000'000;
  candidate += 5000;
  guarded = e.ApplyGuards(candidate, nowNs, &snapped);
  EXPECT_FALSE(snapped);
  EXPECT_LT(guarded, candidate);       // not a jump
  EXPECT_GT(guarded - first, 5000);    // closing faster than real time
  for (int i = 0; i < 200; ++i) {
    nowNs += 5'000'000;
    candidate += 5000;
    guarded = e.ApplyGuards(candidate, nowNs, &snapped);
  }
  EXPECT_NEAR(guarded, candidate, 5000);
}

namespace {

struct StartResult {
  double maxLeadUs = 0;   // clock minus what is heard, largest
  double maxStallUs = 0;  // sound that played while the clock stood still, largest
};

/** From the play command (t = 0) through `ApplyGuards`, with the output starting late. */
StartResult StartUp(const SimulatedOutput& out, double seconds, double stepSec) {
  AudioClockEstimator est;
  est.sampleRate = out.rate;
  est.rate = 1;
  est.ResetSegment(0, 0, 0);
  StartResult r;
  int64_t prev = -1;
  double heardAtChange = 0;
  for (double t = stepSec; t < seconds; t += stepSec) {
    const int64_t nowNs = static_cast<int64_t>(t * 1e9);
    // The output reports its position (a frame count of zero until it plays).
    est.OnTimestamp(out.FramesPlayedAt(t), nowNs);
    est.framesWritten = out.rate / 2 + out.FramesPlayedAt(t);
    bool snapped = false;
    const int64_t clockUs = est.ApplyGuards(est.Media(nowNs), nowNs, &snapped);
    const double heard = out.HeardUs(t);
    r.maxLeadUs = std::max(r.maxLeadUs, static_cast<double>(clockUs) - heard);
    if (clockUs != prev) {
      prev = clockUs;
      heardAtChange = heard;
    }
    r.maxStallUs = std::max(r.maxStallUs, heard - heardAtChange);
  }
  return r;
}

}  // namespace

// The output plays its first frame some time after the play command. Until then the
// clock waits at the segment's start (a wall floor would run it ahead and the
// monotonic guard would then hold it still until the sound caught up: the picture
// leads, then freezes).
TEST(AudioClockDrift, TheStartWaitsForTheOutputInsteadOfRunningAheadAndFreezing) {
  for (double startupSec : {0.06, 0.12, 0.2}) {
    SimulatedOutput out;
    out.startupSec = startupSec;
    const StartResult r = StartUp(out, 2.0, 0.005);
    EXPECT_LT(r.maxLeadUs, 1e6 / 60) << "start-up " << startupSec;
    EXPECT_LT(r.maxStallUs, 40000) << "start-up " << startupSec;
  }
}

// An output that does not report within a quarter of a second (a slow or stuck
// start) no longer holds the clock back: the wall clock since play takes over.
TEST(AudioClockDrift, AnOutputThatNeverReportsDoesNotFreezeTheClock) {
  AudioClockEstimator e;
  e.sampleRate = 48000;
  e.rate = 1;
  e.ResetSegment(0, 0, 1'000'000'000);
  e.framesWritten = 48000;
  EXPECT_EQ(e.Media(1'100'000'000), 0);  // still waiting for the first frame
  EXPECT_NEAR(e.Media(1'300'000'000), 300000, 1);
  EXPECT_NEAR(e.Media(1'800'000'000), 800000, 1);
}
