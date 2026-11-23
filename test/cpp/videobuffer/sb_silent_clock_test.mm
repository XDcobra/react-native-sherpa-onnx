#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>

#include <gtest/gtest.h>

#include "SampleBufferAudioRenderer.h"

using namespace sherpa_onnx::video::preview;

namespace {
void Spin(double seconds) {
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}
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
