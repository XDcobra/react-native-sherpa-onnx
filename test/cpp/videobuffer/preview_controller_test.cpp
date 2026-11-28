#include "preview/PlaybackController.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

bool Has(const HandleResult& r, PreviewEffectKind k) {
  for (const auto& e : r.effects) {
    if (e.kind == k) return true;
  }
  return false;
}

ControllerState ReadyPaused() {
  ControllerState s;
  s.state = PreviewState::Paused;
  s.videoAttached = true;
  s.seekableEndUs = 5'000'000;
  return s;
}

ControllerState Playing() {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.videoAttached = true;
  s.audioPlayable = true;
  s.seekableEndUs = 5'000'000;
  return s;
}

}  // namespace

TEST(PreviewController, PrepareToReady) {
  ControllerState s;
  PreviewInput in;
  in.kind = PreviewInputKind::Prepare;
  auto r = PlaybackController::Handle(s, in, 0);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Preparing);
  EXPECT_TRUE(Has(r, PreviewEffectKind::OpenReaders));
  in.kind = PreviewInputKind::Prepared;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Ready);
  EXPECT_TRUE(Has(r, PreviewEffectKind::ResolveCreate));
}

TEST(PreviewController, LeavingTheHoldWithTheEndReachedEnds) {
  // The end of the picture and of the sound came while the preview held at
  // the newest frame (a buffer finishing, a pump late under load): leaving the
  // hold ends it. Before, it went on playing with a running clock and no
  // input left to end it (22963 ms of an 8000 ms buffer).
  for (PreviewInputKind leave :
       {PreviewInputKind::BufferFinished, PreviewInputKind::DataAvailable}) {
    ControllerState s;
    s.state = PreviewState::Buffering;
    s.isLive = true;
    s.isRecording = true;
    s.resumeAfter = true;
    s.audioPlayable = true;
    s.seekableEndUs = 8'000'000;
    PreviewInput in;
    in.kind = PreviewInputKind::VideoEos;
    s = PlaybackController::Handle(s, in, 7'970'000).state;
    in.kind = PreviewInputKind::AudioEos;
    s = PlaybackController::Handle(s, in, 7'970'000).state;
    s.audioDrained = true;  // drained in a moment it played
    ASSERT_EQ(s.state, PreviewState::Buffering);
    in.kind = leave;
    in.tUs = 8'000'000;
    auto r = PlaybackController::Handle(s, in, 7'970'000);
    ASSERT_TRUE(r.status.ok);
    EXPECT_EQ(r.state.state, PreviewState::Ended) << PreviewInputKindName(leave);
    EXPECT_TRUE(Has(r, PreviewEffectKind::EmitEnded));
    // With loop on it starts over instead.
    s.loop = true;
    r = PlaybackController::Handle(s, in, 7'970'000);
    EXPECT_EQ(r.state.state, PreviewState::Seeking) << PreviewInputKindName(leave);
  }
}

TEST(PreviewController, PlayWithNothingFedStartsTheFeedsWherePreviewStands) {
  // No view and no seek since the prepare: play starts the feeds there and
  // plays (the sound alone). With a view the attach's seek fed them.
  ControllerState s;
  s.state = PreviewState::Ready;
  s.positionUs = 1'500'000;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = PlaybackController::Handle(s, in, 1'500'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_EQ(r.state.gen, 1u);
  bool fed = false;
  for (const auto& e : r.effects) {
    if (e.kind == PreviewEffectKind::StartFeed) {
      fed = true;
      EXPECT_EQ(e.tUs, 1'500'000);
      EXPECT_EQ(e.gen, 1u);
    }
  }
  EXPECT_TRUE(fed);
  EXPECT_TRUE(Has(r, PreviewEffectKind::AudioStart));
  // Fed once: the next play from a pause does not start them again.
  s = r.state;
  in.kind = PreviewInputKind::Pause;
  s = PlaybackController::Handle(s, in, 1'600'000).state;
  in.kind = PreviewInputKind::Play;
  EXPECT_FALSE(Has(PlaybackController::Handle(s, in, 1'600'000), PreviewEffectKind::StartFeed));
  // A view attached: its seek feeds them, a play from ready does not.
  ControllerState v;
  v.state = PreviewState::Ready;
  v.videoAttached = true;
  EXPECT_FALSE(Has(PlaybackController::Handle(v, in, 0), PreviewEffectKind::StartFeed));
}

TEST(PreviewController, PlayPause) {
  ControllerState s;
  s.state = PreviewState::Ready;
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_TRUE(Has(r, PreviewEffectKind::AudioStart));
  in.kind = PreviewInputKind::Pause;
  r = PlaybackController::Handle(r.state, in, 1000);
  EXPECT_EQ(r.state.state, PreviewState::Paused);
  EXPECT_FALSE(r.state.atLiveEdge);
}

TEST(PreviewController, SeekCoalesce) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 1'000'000;
  auto r1 = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r1.state.state, PreviewState::Seeking);
  in.tUs = 2'000'000;
  auto r2 = PlaybackController::Handle(r1.state, in, 0);
  EXPECT_TRUE(Has(r2, PreviewEffectKind::EmitSuperseded));
  in.tUs = 3'000'000;
  auto r3 = PlaybackController::Handle(r2.state, in, 0);
  EXPECT_TRUE(Has(r3, PreviewEffectKind::EmitSuperseded));
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = r3.state.gen;
  shown.shownPtsUs = 3'000'000;
  auto r4 = PlaybackController::Handle(r3.state, shown, 0);
  EXPECT_EQ(r4.state.state, PreviewState::Playing);
  EXPECT_TRUE(Has(r4, PreviewEffectKind::EmitSeekCompleted));
}

TEST(PreviewController, StaleFirstFrameDropped) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 1000;
  auto r = PlaybackController::Handle(s, in, 0);
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = r.state.gen - 1;
  shown.shownPtsUs = 1000;
  auto stale = PlaybackController::Handle(r.state, shown, 0);
  EXPECT_EQ(stale.state.state, PreviewState::Seeking);
  EXPECT_TRUE(stale.effects.empty());
}

TEST(PreviewController, EndedPlayRestarts) {
  ControllerState s;
  s.state = PreviewState::Ended;
  s.seekableEndUs = 4'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
}

TEST(PreviewController, LoopOnEos) {
  auto s = Playing();
  s.loop = true;
  s.positionUs = 7'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::VideoEos;
  auto r = PlaybackController::Handle(s, in, 7'000'000);
  in.kind = PreviewInputKind::AudioEos;
  r = PlaybackController::Handle(r.state, in, 7'000'000);
  // The picture ended: the loop waits for the output to play what it still holds.
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  in.kind = PreviewInputKind::AudioDrained;
  r = PlaybackController::Handle(r.state, in, 7'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
  EXPECT_EQ(r.state.positionUs, 0);
  EXPECT_FALSE(r.state.videoEos);
  EXPECT_FALSE(r.state.audioEos);
}

TEST(PreviewController, FirstFrameShownClearsStaleEos) {
  auto s = Playing();
  s.loop = true;
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  s.gen = 3;
  in.tUs = 0;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  const uint64_t seekGen = r.state.gen;
  in.kind = PreviewInputKind::VideoEos;
  r = PlaybackController::Handle(r.state, in, 0);
  // An audio EOS reported by the feeder of the run before the seek.
  in.kind = PreviewInputKind::AudioEos;
  in.gen = seekGen - 1;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_TRUE(r.state.videoEos);
  EXPECT_FALSE(r.state.audioEos);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = r.state.gen;
  shown.shownPtsUs = 0;
  r = PlaybackController::Handle(r.state, shown, 0);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_FALSE(r.state.videoEos);
  EXPECT_FALSE(r.state.audioEos);
}

// Seeking past the end of the audio track: the audio feeder reaches its end
// at once, long before the first picture is shown. That EOS belongs to the
// current seek and has to outlive the first frame; the feeder reports it only
// once, and without it the position follows an audio estimate that never moves.
TEST(PreviewController, AudioEosDuringSeekSurvivesFirstFrame) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 4'000'000;
  auto r = PlaybackController::Handle(s, in, 0);
  ASSERT_EQ(r.state.state, PreviewState::Seeking);
  in.kind = PreviewInputKind::AudioEos;
  in.gen = r.state.gen;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_TRUE(r.state.audioEos);
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = r.state.gen;
  shown.shownPtsUs = 4'000'000;
  r = PlaybackController::Handle(r.state, shown, 4'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_TRUE(r.state.audioEos);
  EXPECT_TRUE(Has(r, PreviewEffectKind::ClockSetRate));
}

TEST(PreviewController, StaleAudioEosIgnored) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 1'000'000;
  s.gen = 3;
  auto r = PlaybackController::Handle(s, in, 0);
  ASSERT_EQ(r.state.state, PreviewState::Seeking);
  in.kind = PreviewInputKind::AudioEos;
  in.gen = r.state.gen - 1;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_FALSE(r.state.audioEos);
}

TEST(PreviewController, EosEnds) {
  auto s = Playing();
  s.noAudio = true;
  PreviewInput in;
  in.kind = PreviewInputKind::VideoEos;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Ended);
  EXPECT_TRUE(Has(r, PreviewEffectKind::EmitEnded));
}

TEST(PreviewController, StepWhilePlayingSeeksPaused) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::StepFrame;
  in.stepDir = 1;
  in.tUs = 33333;
  in.hasTarget = true;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_FALSE(r.state.resumeAfter);
  EXPECT_EQ(r.state.pendingSeekUs, 33333);
}

TEST(PreviewController, PlayWhileSeekingSetsResume) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 1'000'000;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  in.kind = PreviewInputKind::Play;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
  EXPECT_TRUE(Has(r, PreviewEffectKind::ResolvePlay));
}

TEST(PreviewController, PauseWhileSeekingClearsResume) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.tUs = 1'000'000;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_TRUE(r.state.resumeAfter);
  in.kind = PreviewInputKind::Pause;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_FALSE(r.state.resumeAfter);
  EXPECT_TRUE(Has(r, PreviewEffectKind::ResolvePause));
}

TEST(PreviewController, StepWhilePaused) {
  auto s = ReadyPaused();
  PreviewInput in;
  in.kind = PreviewInputKind::StepFrame;
  in.stepDir = 1;
  in.tUs = 33333;
  in.hasTarget = true;
  auto r = PlaybackController::Handle(s, in, 1000);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_FALSE(r.state.resumeAfter);
  EXPECT_EQ(r.state.pendingSeekUs, 33333);
}

TEST(PreviewController, StepWhileSeekingSupersedes) {
  auto s = ReadyPaused();
  PreviewInput in;
  in.kind = PreviewInputKind::StepFrame;
  in.stepDir = 1;
  in.tUs = 33333;
  in.hasTarget = true;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  in.tUs = 66666;
  auto r2 = PlaybackController::Handle(r.state, in, 33333);
  EXPECT_TRUE(r2.status.ok);
  EXPECT_EQ(r2.state.state, PreviewState::Seeking);
  EXPECT_TRUE(Has(r2, PreviewEffectKind::EmitSuperseded));
  EXPECT_EQ(r2.state.pendingSeekUs, 66666);
  EXPECT_FALSE(r2.state.resumeAfter);
}

TEST(PreviewController, ReleaseIdempotent) {
  ControllerState s;
  s.state = PreviewState::Ready;
  PreviewInput in;
  in.kind = PreviewInputKind::Release;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Released);
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Released);
  in.kind = PreviewInputKind::Play;
  r = PlaybackController::Handle(r.state, in, 0);
  EXPECT_EQ(r.status.errorCode, kErrPreviewDestroyed);
}

TEST(PreviewController, RendererFailRetryThenError) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::RendererFailed;
  auto r = PlaybackController::Handle(s, in, 0, 1'000'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  in.kind = PreviewInputKind::RendererFailed;
  r = PlaybackController::Handle(r.state, in, 0, 1'100'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Error);
  EXPECT_TRUE(Has(r, PreviewEffectKind::EmitError));
}

TEST(PreviewController, DetachAttachWhilePlaying) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceDetached;
  auto r = PlaybackController::Handle(s, in, 2'000'000);
  EXPECT_FALSE(r.state.videoAttached);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  in.kind = PreviewInputKind::SurfaceAttached;
  r = PlaybackController::Handle(r.state, in, 2'000'000);
  EXPECT_TRUE(Has(r, PreviewEffectKind::RequestDecoder));
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
}

TEST(PreviewController, AudioFailedHandsOver) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::AudioFailed;
  in.status = Status::Fail(kErrPreviewAudioOutputFailed, "track");
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_TRUE(Has(r, PreviewEffectKind::SwitchMonotonicClock));
  EXPECT_TRUE(Has(r, PreviewEffectKind::EmitAudioUnavailable));
}

TEST(PreviewController, BufferingRoundtrip) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::DataStarved;
  auto r = PlaybackController::Handle(s, in, 5000);
  EXPECT_EQ(r.state.state, PreviewState::Buffering);
  in.kind = PreviewInputKind::DataAvailable;
  r = PlaybackController::Handle(r.state, in, 5000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
}

TEST(PreviewController, SeekLiveEdgeOnOfflineIllegal) {
  auto s = Playing();
  s.isLive = false;
  PreviewInput in;
  in.kind = PreviewInputKind::SeekLiveEdge;
  auto r = PlaybackController::Handle(s, in, 0);
  EXPECT_EQ(r.status.errorCode, kErrPreviewInvalidState);
}

// The sound ends before the picture (real clips often keep the picture 0.5-1 s
// longer). The clock then runs on the wall from the moment the sound ended, whether
// the output is dry or was paused at its end: nothing here pauses or stops the
// preview, and the end of the picture ends it or loops it.
TEST(PreviewController, SoundEndingBeforeThePictureMovesTheClockOn) {
  auto s = Playing();
  s.positionUs = 9'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioEos;
  auto r = PlaybackController::Handle(s, in, 9'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_TRUE(r.state.audioEos);
  ASSERT_TRUE(Has(r, PreviewEffectKind::ClockSetRate));
  for (const auto& e : r.effects) {
    if (e.kind != PreviewEffectKind::ClockSetRate) continue;
    EXPECT_EQ(e.rate, 1);
    EXPECT_EQ(e.tUs, 9'000'000);
  }
  EXPECT_FALSE(Has(r, PreviewEffectKind::AudioPause));
  EXPECT_FALSE(Has(r, PreviewEffectKind::AudioStart));
  // The output played what it held long before the picture ends.
  in.kind = PreviewInputKind::AudioDrained;
  r = PlaybackController::Handle(r.state, in, 9'500'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  // The last pictures are still shown; at their end the preview ends.
  in.kind = PreviewInputKind::VideoEos;
  auto end = PlaybackController::Handle(r.state, in, 10'000'000);
  EXPECT_EQ(end.state.state, PreviewState::Ended);
  EXPECT_TRUE(Has(end, PreviewEffectKind::EmitEnded));
}

TEST(PreviewController, SoundEndingBeforeThePictureStillLoops) {
  auto s = Playing();
  s.loop = true;
  s.positionUs = 9'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioEos;
  auto r = PlaybackController::Handle(s, in, 9'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  in.kind = PreviewInputKind::AudioDrained;
  r = PlaybackController::Handle(r.state, in, 9'500'000);
  in.kind = PreviewInputKind::VideoEos;
  r = PlaybackController::Handle(r.state, in, 10'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
  EXPECT_TRUE(Has(r, PreviewEffectKind::FlushAll));
}

TEST(PreviewController, PlayWhilePlayingIsANoOp) {
  auto s = Playing();
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = PlaybackController::Handle(s, in, 1000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_EQ(r.state.gen, s.gen);
  EXPECT_TRUE(Has(r, PreviewEffectKind::ResolvePlay));
  EXPECT_FALSE(Has(r, PreviewEffectKind::AudioStart));
  EXPECT_FALSE(Has(r, PreviewEffectKind::ClockSetRate));
  EXPECT_FALSE(Has(r, PreviewEffectKind::EmitStateChanged));
  // Twice in a row, still fine.
  r = PlaybackController::Handle(r.state, in, 2000);
  EXPECT_TRUE(r.status.ok);
}

TEST(PreviewController, PauseWhileNotPlayingIsANoOp) {
  PreviewInput in;
  in.kind = PreviewInputKind::Pause;
  for (PreviewState st :
       {PreviewState::Paused, PreviewState::Ready, PreviewState::Ended}) {
    ControllerState s = ReadyPaused();
    s.state = st;
    auto r = PlaybackController::Handle(s, in, 1000);
    ASSERT_TRUE(r.status.ok) << PreviewStateName(st);
    EXPECT_EQ(r.state.state, st);
    EXPECT_TRUE(Has(r, PreviewEffectKind::ResolvePause));
    EXPECT_FALSE(Has(r, PreviewEffectKind::AudioPause));
    EXPECT_FALSE(Has(r, PreviewEffectKind::EmitStateChanged));
  }
  // Play, pause, pause: both pauses succeed.
  ControllerState s = Playing();
  auto r = PlaybackController::Handle(s, in, 1000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Paused);
  r = PlaybackController::Handle(r.state, in, 1100);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Paused);
}

TEST(PreviewController, PlayPauseStillRejectBeforePrepareAndAfterFailure) {
  PreviewInput play;
  play.kind = PreviewInputKind::Play;
  PreviewInput pause;
  pause.kind = PreviewInputKind::Pause;
  for (PreviewState st :
       {PreviewState::Idle, PreviewState::Preparing, PreviewState::Error}) {
    ControllerState s;
    s.state = st;
    EXPECT_FALSE(PlaybackController::Handle(s, play, 0).status.ok)
        << PreviewStateName(st);
    EXPECT_FALSE(PlaybackController::Handle(s, pause, 0).status.ok)
        << PreviewStateName(st);
  }
  ControllerState rel;
  rel.state = PreviewState::Released;
  auto r = PlaybackController::Handle(rel, play, 0);
  EXPECT_FALSE(r.status.ok);
  EXPECT_FALSE(PlaybackController::Handle(rel, pause, 0).status.ok);
}
