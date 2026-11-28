// App background / foreground and a sound output the platform reset: what the
// controller does (the iOS freeze after a suspension, the seek that ran into
// the background).

#include "preview/PlaybackController.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

int Count(const HandleResult& r, PreviewEffectKind k) {
  int n = 0;
  for (const auto& e : r.effects) n += e.kind == k ? 1 : 0;
  return n;
}

const PreviewEffect* First(const HandleResult& r, PreviewEffectKind k) {
  for (const auto& e : r.effects) {
    if (e.kind == k) return &e;
  }
  return nullptr;
}

// Where the seek's feed starts (-1: no feed).
int64_t FeedAt(const HandleResult& r) {
  const PreviewEffect* e = First(r, PreviewEffectKind::StartFeed);
  return e != nullptr ? e->tUs : -1;
}

// The first clock rate asked for (-1: none).
double RateOf(const HandleResult& r) {
  const PreviewEffect* e = First(r, PreviewEffectKind::ClockSetRate);
  return e != nullptr ? e->rate : -1;
}

ControllerState Playing(bool pauseOnBackground) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.videoAttached = true;
  s.audioPlayable = true;
  s.pauseOnBackground = pauseOnBackground;
  s.seekableEndUs = 10'000'000;
  s.positionUs = 2'000'000;
  s.gen = 3;
  return s;
}

PreviewInput In(PreviewInputKind k) {
  PreviewInput in;
  in.kind = k;
  return in;
}

PreviewInput Background(bool suspends) {
  PreviewInput in = In(PreviewInputKind::AppBackground);
  in.suspends = suspends;
  return in;
}

// A seek's first frame: the seek ends, the clock gets its one rate change.
HandleResult Shown(const ControllerState& s, int64_t ptsUs) {
  PreviewInput in = In(PreviewInputKind::FirstFrameShown);
  in.gen = s.gen;
  in.shownPtsUs = ptsUs;
  return PlaybackController::Handle(s, in, ptsUs);
}

}  // namespace

// A seek that was going to play on when the app went to the background (a
// loop, a decoder restart, a seek command): with pauseOnBackground it no
// longer starts playback there. Before, the background left the seek alone
// and its first frame started the clock in the background.
TEST(PreviewLifecycle, ASeekRunningIntoTheBackgroundEndsPaused) {
  ControllerState s = Playing(true);
  s.state = PreviewState::Seeking;
  s.resumeAfter = true;
  s.pendingSeekUs = 1'500'000;
  auto r = PlaybackController::Handle(s, Background(false), 1'500'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_FALSE(r.state.resumeAfter);
  auto shown = Shown(r.state, 1'500'000);
  EXPECT_EQ(shown.state.state, PreviewState::Paused);
  const PreviewEffect* clk = First(shown, PreviewEffectKind::ClockSetRate);
  ASSERT_NE(clk, nullptr);
  EXPECT_EQ(clk->rate, 0);
  EXPECT_EQ(Count(shown, PreviewEffectKind::AudioStart), 0);
  EXPECT_EQ(Count(shown, PreviewEffectKind::ResolveSeek), 1) << "the seek still settles";
}

// pauseOnBackground: false keeps playing where the app runs in the background
// (Android, iOS with the `audio` background mode).
TEST(PreviewLifecycle, KeepPlayingStaysPlayingWhenTheAppIsNotSuspended) {
  for (PreviewState st : {PreviewState::Playing, PreviewState::Seeking}) {
    ControllerState s = Playing(false);
    s.state = st;
    s.resumeAfter = true;
    auto r = PlaybackController::Handle(s, Background(false), 2'000'000);
    ASSERT_TRUE(r.status.ok);
    EXPECT_EQ(r.state.state, st);
    EXPECT_TRUE(r.state.resumeAfter);
    EXPECT_FALSE(r.state.resumeOnForeground);
    EXPECT_TRUE(r.effects.empty());
  }
}

// iOS suspends an app without the `audio` background mode: a preview that
// asked to keep playing holds (clock stopped, sound paused) and plays on when
// the app is back, from where it was, after a seek there (output flushed and
// fed again) and one rate change at the seek's first frame.
TEST(PreviewLifecycle, ASuspendedAppHoldsAndRestartsTheOutputWhenBack) {
  ControllerState s = Playing(false);
  auto bg = PlaybackController::Handle(s, Background(true), 2'000'000);
  ASSERT_TRUE(bg.status.ok);
  EXPECT_EQ(bg.state.state, PreviewState::Paused);
  EXPECT_TRUE(bg.state.resumeOnForeground);
  const PreviewEffect* stop = First(bg, PreviewEffectKind::ClockSetRate);
  ASSERT_NE(stop, nullptr);
  EXPECT_EQ(stop->rate, 0);
  EXPECT_EQ(Count(bg, PreviewEffectKind::AudioPause), 1);

  auto fg = PlaybackController::Handle(bg.state, In(PreviewInputKind::AppForeground),
                                       2'000'000);
  ASSERT_TRUE(fg.status.ok);
  EXPECT_EQ(fg.state.state, PreviewState::Seeking);
  EXPECT_TRUE(fg.state.resumeAfter);
  EXPECT_FALSE(fg.state.resumeOnForeground);
  EXPECT_EQ(fg.state.gen, s.gen + 1);
  EXPECT_EQ(Count(fg, PreviewEffectKind::FlushAll), 1);
  const PreviewEffect* feed = First(fg, PreviewEffectKind::StartFeed);
  ASSERT_NE(feed, nullptr);
  EXPECT_EQ(feed->tUs, 2'000'000);
  EXPECT_EQ(Count(fg, PreviewEffectKind::AudioStart), 0);
  EXPECT_EQ(Count(fg, PreviewEffectKind::EmitSeekCompleted), 0);

  auto shown = Shown(fg.state, 2'000'000);
  EXPECT_EQ(shown.state.state, PreviewState::Playing);
  EXPECT_EQ(Count(shown, PreviewEffectKind::ClockSetRate), 1);
  EXPECT_EQ(RateOf(shown), 1);
  EXPECT_EQ(Count(shown, PreviewEffectKind::AudioStart), 1);
}

// The freeze: a seek whose start was pending when the app was suspended. It
// holds in the background (no start there) and starts over at its target when
// the app is back; the seek command it carries settles from that seek, not as
// superseded.
TEST(PreviewLifecycle, ASeekHeldByTheSuspensionStartsOverAtItsTarget) {
  ControllerState s = Playing(false);
  s.state = PreviewState::Seeking;
  s.resumeAfter = true;
  s.pendingSeekUs = 1'600'000;
  s.seekRequestedUs = 1'600'000;
  auto bg = PlaybackController::Handle(s, Background(true), 1'600'000);
  ASSERT_TRUE(bg.status.ok);
  EXPECT_EQ(bg.state.state, PreviewState::Seeking);
  EXPECT_FALSE(bg.state.resumeAfter);
  EXPECT_TRUE(bg.state.resumeOnForeground);
  // Its first frame in the background: paused, no start.
  auto shownBg = Shown(bg.state, 1'600'000);
  EXPECT_EQ(RateOf(shownBg), 0);
  // Back while it still runs (the picture is not drawn in the background).
  auto fg = PlaybackController::Handle(bg.state, In(PreviewInputKind::AppForeground),
                                       1'610'000);
  ASSERT_TRUE(fg.status.ok);
  EXPECT_EQ(fg.state.state, PreviewState::Seeking);
  EXPECT_TRUE(fg.state.resumeAfter);
  EXPECT_EQ(fg.state.gen, s.gen + 1);
  EXPECT_EQ(FeedAt(fg), 1'600'000);
  EXPECT_EQ(fg.state.seekRequestedUs, 1'600'000);
  EXPECT_EQ(Count(fg, PreviewEffectKind::EmitSuperseded), 0);
  auto shown = Shown(fg.state, 1'600'000);
  EXPECT_EQ(shown.state.state, PreviewState::Playing);
  EXPECT_EQ(Count(shown, PreviewEffectKind::ResolveSeek), 1);
}

// A preview that followed the live edge of a recording buffer follows it
// again after the return (the hold's pause stopped following).
TEST(PreviewLifecycle, AHeldLivePreviewFollowsTheEdgeAgainWhenBack) {
  ControllerState s = Playing(false);
  s.isLive = true;
  s.isRecording = true;
  s.atLiveEdge = true;
  s.liveEdgeUs = 9'000'000;
  s.liveTargetLatencyUs = 500'000;
  s.positionUs = 8'500'000;
  auto bg = PlaybackController::Handle(s, Background(true), 8'500'000);
  ASSERT_TRUE(bg.status.ok);
  EXPECT_FALSE(bg.state.atLiveEdge) << "paused: not following";
  bg.state.liveEdgeUs = 15'000'000;  // the recording went on
  auto fg = PlaybackController::Handle(bg.state, In(PreviewInputKind::AppForeground),
                                       8'500'000);
  ASSERT_TRUE(fg.status.ok);
  EXPECT_EQ(fg.state.state, PreviewState::Seeking);
  EXPECT_TRUE(fg.state.atLiveEdge);
  EXPECT_FALSE(fg.state.resumeAtLiveEdge);
  // A preview that did not follow the edge does not start to.
  s.atLiveEdge = false;
  bg = PlaybackController::Handle(s, Background(true), 8'500'000);
  fg = PlaybackController::Handle(bg.state, In(PreviewInputKind::AppForeground), 8'500'000);
  EXPECT_FALSE(fg.state.atLiveEdge);
}

// A pause while the app is in the background is the app's own: the preview
// stays paused when the app is back, and its next play is a plain one (a
// paused output starts after a suspension as it is; on the iPhone a mixer
// paused across the background played on every time without a refeed).
TEST(PreviewLifecycle, APauseInTheBackgroundStaysPausedWhenBack) {
  ControllerState s = Playing(false);
  auto bg = PlaybackController::Handle(s, Background(true), 2'000'000);
  auto paused = PlaybackController::Handle(bg.state, In(PreviewInputKind::Pause), 2'000'000);
  ASSERT_TRUE(paused.status.ok);
  EXPECT_FALSE(paused.state.resumeOnForeground);
  auto fg = PlaybackController::Handle(paused.state, In(PreviewInputKind::AppForeground),
                                       2'000'000);
  ASSERT_TRUE(fg.status.ok);
  EXPECT_EQ(fg.state.state, PreviewState::Paused);
  EXPECT_FALSE(fg.state.refeedOnStart);
  EXPECT_TRUE(fg.effects.empty());
  auto play = PlaybackController::Handle(fg.state, In(PreviewInputKind::Play), 2'000'000);
  ASSERT_TRUE(play.status.ok);
  EXPECT_EQ(play.state.state, PreviewState::Playing);
  EXPECT_EQ(Count(play, PreviewEffectKind::StartFeed), 0);
}

// After the platform flushed the output of a paused preview, its next play
// seeks to the position first (flush, feed, one rate change); the play after
// that is a plain one again.
TEST(PreviewLifecycle, APlayAfterAnOutputResetRefeeds) {
  ControllerState s = Playing(true);
  s.state = PreviewState::Paused;
  auto reset = PlaybackController::Handle(s, In(PreviewInputKind::AudioOutputReset), 2'000'000);
  ASSERT_TRUE(reset.state.refeedOnStart);
  auto play = PlaybackController::Handle(reset.state, In(PreviewInputKind::Play), 2'000'000);
  ASSERT_TRUE(play.status.ok);
  EXPECT_EQ(play.state.state, PreviewState::Seeking);
  EXPECT_TRUE(play.state.resumeAfter);
  EXPECT_FALSE(play.state.refeedOnStart);
  EXPECT_EQ(FeedAt(play), 2'000'000);
  EXPECT_EQ(Count(play, PreviewEffectKind::ResolvePlay), 1);
  EXPECT_EQ(Count(play, PreviewEffectKind::AudioStart), 0) << "the seek's frame starts it";
  auto shown = Shown(play.state, 2'000'000);
  auto pause2 = PlaybackController::Handle(shown.state, In(PreviewInputKind::Pause), 2'100'000);
  auto play2 = PlaybackController::Handle(pause2.state, In(PreviewInputKind::Play), 2'100'000);
  EXPECT_EQ(play2.state.state, PreviewState::Playing);
}

// pauseOnBackground (the default) pauses for good: the return does not play.
TEST(PreviewLifecycle, PauseOnBackgroundStaysPausedWhenBack) {
  for (bool suspends : {false, true}) {
    ControllerState s = Playing(true);
    auto bg = PlaybackController::Handle(s, Background(suspends), 2'000'000);
    EXPECT_EQ(bg.state.state, PreviewState::Paused);
    EXPECT_FALSE(bg.state.resumeOnForeground);
    auto fg = PlaybackController::Handle(bg.state, In(PreviewInputKind::AppForeground),
                                         2'000'000);
    EXPECT_EQ(fg.state.state, PreviewState::Paused);
    EXPECT_FALSE(fg.state.refeedOnStart);
  }
}

// A preview that played on in the background (it was not suspended) is left
// alone when the app is back, unless its clock stands still.
TEST(PreviewLifecycle, TheReturnRestartsARunningPreviewOnlyWhenItsClockStalled) {
  ControllerState s = Playing(false);
  auto fg = PlaybackController::Handle(s, In(PreviewInputKind::AppForeground), 2'000'000);
  ASSERT_TRUE(fg.status.ok);
  EXPECT_EQ(fg.state.state, PreviewState::Playing);
  EXPECT_TRUE(fg.effects.empty());
  PreviewInput stalled = In(PreviewInputKind::AppForeground);
  stalled.clockStalled = true;
  fg = PlaybackController::Handle(s, stalled, 2'000'000);
  EXPECT_EQ(fg.state.state, PreviewState::Seeking);
  EXPECT_TRUE(fg.state.resumeAfter);
  EXPECT_EQ(FeedAt(fg), 2'000'000);
}

// The platform flushed the sound output (iOS: the renderer flushed itself): a
// playing preview restarts it at once, a paused one on its next play, a seek
// that runs starts over.
TEST(PreviewLifecycle, AnOutputResetFeedsTheOutputAgain) {
  ControllerState s = Playing(true);
  s.atLiveEdge = false;
  auto r = PlaybackController::Handle(s, In(PreviewInputKind::AudioOutputReset), 2'500'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
  EXPECT_EQ(FeedAt(r), 2'500'000);

  ControllerState paused = Playing(true);
  paused.state = PreviewState::Paused;
  r = PlaybackController::Handle(paused, In(PreviewInputKind::AudioOutputReset), 2'500'000);
  EXPECT_EQ(r.state.state, PreviewState::Paused);
  EXPECT_TRUE(r.state.refeedOnStart);
  EXPECT_TRUE(r.effects.empty());

  ControllerState seeking = Playing(true);
  seeking.state = PreviewState::Seeking;
  seeking.resumeAfter = true;
  seeking.pendingSeekUs = 4'000'000;
  r = PlaybackController::Handle(seeking, In(PreviewInputKind::AudioOutputReset), 4'000'000);
  EXPECT_EQ(r.state.gen, seeking.gen + 1);
  EXPECT_EQ(FeedAt(r), 4'000'000);

  // Without sound there is nothing to feed again.
  ControllerState silent = paused;
  silent.audioPlayable = false;
  r = PlaybackController::Handle(silent, In(PreviewInputKind::AudioOutputReset), 2'500'000);
  EXPECT_FALSE(r.state.refeedOnStart);
}

// A recording live buffer: leaving the hold at the edge after an output reset
// goes through a seek too, still following the edge.
TEST(PreviewLifecycle, LeavingALiveHoldAfterAnOutputResetRefeeds) {
  ControllerState s = Playing(false);
  s.state = PreviewState::Buffering;
  s.resumeAfter = true;
  s.isLive = true;
  s.isRecording = true;
  s.atLiveEdge = true;
  s.liveEdgeUs = 9'000'000;
  s.liveTargetLatencyUs = 500'000;
  auto fg = PlaybackController::Handle(s, In(PreviewInputKind::AudioOutputReset), 8'500'000);
  EXPECT_EQ(fg.state.state, PreviewState::Buffering);
  EXPECT_TRUE(fg.state.refeedOnStart);
  auto more = PlaybackController::Handle(fg.state, In(PreviewInputKind::DataAvailable),
                                         8'500'000);
  ASSERT_TRUE(more.status.ok);
  EXPECT_EQ(more.state.state, PreviewState::Seeking);
  EXPECT_TRUE(more.state.resumeAfter);
  EXPECT_TRUE(more.state.atLiveEdge);
}

// Before the preview is prepared, and after it is gone, the app's state
// changes nothing.
TEST(PreviewLifecycle, TheReturnBeforePrepareOrAfterReleaseChangesNothing) {
  for (PreviewState st : {PreviewState::Idle, PreviewState::Preparing,
                          PreviewState::Error}) {
    ControllerState s;
    s.state = st;
    s.audioPlayable = true;
    for (PreviewInputKind k :
         {PreviewInputKind::AppForeground, PreviewInputKind::AudioOutputReset}) {
      auto r = PlaybackController::Handle(s, In(k), 0);
      EXPECT_EQ(r.state.state, st);
      EXPECT_FALSE(r.state.refeedOnStart);
      EXPECT_TRUE(r.effects.empty());
    }
  }
}
