#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>

#include <gtest/gtest.h>

#include <atomic>

#include "SampleBufferAudioRenderer.h"

using namespace sherpa_onnx::video::preview;

namespace {
void Spin(double seconds) {
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

void PostAutomaticFlush(void* renderer) {
  [[NSNotificationCenter defaultCenter]
      postNotificationName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification
                    object:(__bridge AVSampleBufferAudioRenderer*)renderer
                  userInfo:@{
                    AVSampleBufferAudioRendererFlushTimeKey :
                        [NSValue valueWithCMTime:CMTimeMake(1, 2)]
                  }];
}
}  // namespace

// The renderer flushed itself (an output or route change, media services
// reset): what it held is gone and it plays nothing until it is fed again. The
// owner hears of it (onOutputReset) and restarts the output; a renderer that
// was replaced (the next seek's Open) or closed no longer calls it.
TEST(SampleBufferOutputReset, AnAutomaticFlushOfTheCurrentRendererReachesTheOwner) {
  SampleBufferAudioRenderer out;
  ASSERT_TRUE(out.Open(48000, 2).ok);
  std::atomic<int> resets{0};
  out.onOutputReset = [&] { resets.fetch_add(1); };
  void* first = out.renderer();
  PostAutomaticFlush(first);
  EXPECT_EQ(resets.load(), 1);

  // Every seek opens a new renderer: only the current one counts.
  ASSERT_TRUE(out.Open(48000, 2).ok);
  void* second = out.renderer();
  ASSERT_NE(second, first);
  PostAutomaticFlush(first);
  EXPECT_EQ(resets.load(), 1);
  PostAutomaticFlush(second);
  EXPECT_EQ(resets.load(), 2);

  // Our own flush (a seek) is not an automatic one.
  out.Flush(1);
  EXPECT_EQ(resets.load(), 2);

  AVSampleBufferAudioRenderer* kept = (__bridge AVSampleBufferAudioRenderer*)second;
  [kept retain];
  out.Close();
  PostAutomaticFlush((__bridge void*)kept);
  EXPECT_EQ(resets.load(), 2) << "a closed output no longer calls its owner";
  [kept release];
}

// The return from the background asks the clock whether it stands still
// although it was asked to run (the freeze: rate 1, timebase stopped).
TEST(SampleBufferOutputReset, TheClockStallsWhenItWasAskedToRunAndStandsStill) {
  auto clock = SynchronizerClock::CreateStandalone();
  ASSERT_NE(clock, nullptr);
  EXPECT_FALSE(clock->Stalled()) << "never asked to run";
  clock->SetRate(1.0, 0);
  Spin(0.1);
  EXPECT_FALSE(clock->Stalled()) << "it runs";
  clock->SetRate(0.0, 0);
  Spin(0.05);
  EXPECT_FALSE(clock->Stalled()) << "paused is not stalled";

  // Asked to run, then stopped by someone else (the system, while the app was
  // suspended): the clock asked for rate 1, the timebase stands still.
  SampleBufferAudioRenderer out;
  ASSERT_TRUE(out.Open(48000, 2).ok);
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)out.synchronizer();
  SynchronizerClock withSound(out.synchronizer());
  withSound.SetRate(1.0, 0);
  [sync setRate:0 time:kCMTimeInvalid];
  Spin(0.05);
  EXPECT_TRUE(withSound.Stalled());
  withSound.SetRate(0.0, 0);
  EXPECT_FALSE(withSound.Stalled());
  out.Close();
}
