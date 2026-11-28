#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <objc/runtime.h>

#include <gtest/gtest.h>

#include "SampleBufferAudioRenderer.h"

using namespace sherpa_onnx::video::preview;

namespace {
void Spin(double seconds) {
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

// Counts the `setRate:time:` calls every synchronizer receives while alive.
int gSetRateCalls = 0;
CMTime gLastSetRateTime = kCMTimeInvalid;
IMP gOriginalSetRate = nullptr;
void CountingSetRate(id self, SEL cmd, float rate, CMTime time) {
  ++gSetRateCalls;
  gLastSetRateTime = time;
  reinterpret_cast<void (*)(id, SEL, float, CMTime)>(gOriginalSetRate)(self, cmd, rate, time);
}
struct CountSetRateCalls {
  Method method;
  CountSetRateCalls()
      : method(class_getInstanceMethod([AVSampleBufferRenderSynchronizer class],
                                       @selector(setRate:time:))) {
    gOriginalSetRate = method_setImplementation(method, reinterpret_cast<IMP>(CountingSetRate));
    gSetRateCalls = 0;
  }
  ~CountSetRateCalls() { method_setImplementation(method, gOriginalSetRate); }
};
}  // namespace

// A clip without an audio track still needs a media clock that the display
// layer follows. Without it the layer has no timebase and shows every frame as
// soon as it is enqueued, so the picture runs ahead of the reported position.
TEST(SilentPreviewClock, StandaloneClockRunsAndPauses) {
  auto clock = SynchronizerClock::CreateStandalone();
  ASSERT_NE(clock, nullptr);
  EXPECT_FALSE(clock->audioMastered());
  EXPECT_EQ(clock->NowMediaUs(), 0);
  clock->SetRate(1.0, 2'000'000);
  Spin(0.2);
  const int64_t running = clock->NowMediaUs();
  EXPECT_GE(running, 2'150'000);
  EXPECT_LT(running, 2'600'000);
  clock->SetRate(0.0, running);
  const int64_t paused = clock->NowMediaUs();
  Spin(0.15);
  EXPECT_NEAR(static_cast<double>(clock->NowMediaUs()),
              static_cast<double>(paused), 5000.0);
}

TEST(SilentPreviewClock, DisplayLayerJoinsTheClockOnce) {
  auto clock = SynchronizerClock::CreateStandalone();
  ASSERT_NE(clock, nullptr);
  AVSampleBufferDisplayLayer* layer = [[AVSampleBufferDisplayLayer alloc] init];
  ASSERT_NE(layer, nil);
  EXPECT_TRUE(clock->AttachVideoLayer((__bridge void*)layer));
  // Attaching the same layer again keeps it attached and does not fail.
  EXPECT_TRUE(clock->AttachVideoLayer((__bridge void*)layer));
  EXPECT_FALSE(clock->AttachVideoLayer(nullptr));
  clock->SetRate(1.0, 0);
  Spin(0.05);
  EXPECT_NE(layer.sampleBufferRenderer.status,
            AVQueuedSampleBufferRenderingStatusFailed);
}

// The synchronizer's rate is the clock's: the player (and the mixer) set it
// with SynchronizerClock::SetRate right before they start or pause the sound.
// A second `setRate:time:` from the audio renderer that set the time again
// while the first change was still being applied now and then left the
// synchronizer at rate 1 with its timebase stopped (iOS 16: the position froze
// after a live hold until the resync seek).
TEST(SilentPreviewClock, AudioStartAndPauseLeaveTheClocksRateChangeAlone) {
  SampleBufferAudioRenderer out;
  ASSERT_TRUE(out.Open(48000, 2).ok);
  SynchronizerClock clock(out.synchronizer());
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)out.synchronizer();
  CountSetRateCalls count;
  clock.SetRate(1.0, 2'000'000);
  EXPECT_EQ(gSetRateCalls, 1);
  out.Start();
  EXPECT_EQ(gSetRateCalls, 1);
  // The synchronizer applies a change asynchronously: its rate is read once
  // it has settled.
  Spin(0.1);
  EXPECT_EQ(sync.rate, 1.0f);
  clock.SetRate(0.0, 2'000'000);
  EXPECT_EQ(gSetRateCalls, 2);
  out.Pause();
  EXPECT_EQ(gSetRateCalls, 2);
  Spin(0.1);
  EXPECT_EQ(sync.rate, 0.0f);
  EXPECT_NEAR(CMTimeGetSeconds(sync.currentTime), 2.0, 1e-6);
  out.Close();
}

// Without the clock (the mixer stops its output with Pause alone), Start and
// Pause still run and stop the synchronizer, where it stands.
TEST(SilentPreviewClock, AudioStartAndPauseStillDriveTheOutputOnTheirOwn) {
  SampleBufferAudioRenderer out;
  ASSERT_TRUE(out.Open(48000, 2).ok);
  SynchronizerClock clock(out.synchronizer());
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)out.synchronizer();
  clock.SetRate(0.0, 1'500'000);
  Spin(0.1);
  CountSetRateCalls count;
  out.Start();
  EXPECT_EQ(gSetRateCalls, 1);
  EXPECT_FALSE(CMTIME_IS_VALID(gLastSetRateTime));
  Spin(0.1);
  EXPECT_EQ(sync.rate, 1.0f);
  out.Pause();
  EXPECT_EQ(gSetRateCalls, 2);
  EXPECT_FALSE(CMTIME_IS_VALID(gLastSetRateTime));
  Spin(0.1);
  EXPECT_EQ(sync.rate, 0.0f);
  EXPECT_GE(CMTimeGetSeconds(sync.currentTime), 1.5 - 1e-6);
  EXPECT_LT(CMTimeGetSeconds(sync.currentTime), 1.8);
  out.Close();
}
