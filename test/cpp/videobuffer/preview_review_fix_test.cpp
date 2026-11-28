// Regression tests for the P12 preview review (R-2 .. R-7).
#include "preview/PlaybackController.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "preview/SurfaceHandOver.h"
#include "VideoRegistry.h"
#include "synth.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

struct EventLog {
  std::mutex mu;
  std::vector<std::string> types;
  int Count(const std::string& t) {
    std::lock_guard<std::mutex> l(mu);
    int n = 0;
    for (const auto& x : types) n += x == t;
    return n;
  }
};

}  // namespace

// R-2: a seek while no video renderer is attached (view unmounted) ran
// FirstFrameShown but dropped its effects: clock rate stayed 0, no
// seekCompleted.
TEST(PreviewReviewFix, SeekWithoutVideoRendererRunsFirstFrameEffects) {
  auto log = std::make_shared<EventLog>();
  PreviewRegistry::Instance().SetEventSink(
      [log](const std::string& type, const std::string&, const std::string&) {
        std::lock_guard<std::mutex> l(log->mu);
        log->types.push_back(type);
      });
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto player = std::make_shared<PreviewPlayer>("vprev_r2", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Play}, 0).status.ok);
  ASSERT_EQ(player->state().state, PreviewState::Playing);

  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 200'000;
  seek.mode = SeekMode::Accurate;
  ASSERT_TRUE(player->Post(seek, 0).status.ok);

  EXPECT_EQ(player->state().state, PreviewState::Playing);
  EXPECT_EQ(log->Count("seekCompleted"), 1);
  // The clock runs again after the seek.
  const int64_t a = player->clock()->NowMediaUs();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  const int64_t b = player->clock()->NowMediaUs();
  EXPECT_GT(b, a) << "clock stayed at rate 0 after the seek";

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

// R-2: an audio-only player (no video renderer) never reached Ended: the
// controller waited for a videoEos that nothing posts.
TEST(PreviewReviewFix, EndsWhenOnlyAudioRemainsAndNoVideoRenderer) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.audioPlayable = true;
  s.noVideoRenderer = true;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioEos;
  auto r = PlaybackController::Handle(s, in, 5'000'000);
  ASSERT_TRUE(r.status.ok);
  // The feeder is done, the output still plays what it buffers: not ended yet, the
  // output keeps running.
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  for (const auto& e : r.effects) EXPECT_NE(e.kind, PreviewEffectKind::AudioPause);
  in.kind = PreviewInputKind::AudioDrained;
  r = PlaybackController::Handle(r.state, in, 5'000'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Ended);
  bool paused = false;
  for (const auto& e : r.effects) paused |= e.kind == PreviewEffectKind::AudioPause;
  EXPECT_TRUE(paused);
}

TEST(PreviewReviewFix, LoopWithoutVideoRendererWrapsOnlyWhenTheSoundIsPlayedOut) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.audioPlayable = true;
  s.noVideoRenderer = true;
  s.loop = true;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioEos;
  auto r = PlaybackController::Handle(s, in, 5'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  in.kind = PreviewInputKind::AudioDrained;
  r = PlaybackController::Handle(r.state, in, 5'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
}

TEST(PreviewReviewFix, WaitsForVideoEosWhenARendererIsAttached) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.audioPlayable = true;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioEos;
  auto r = PlaybackController::Handle(s, in, 5'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
}

// R-3: the end arrived while paused (pause after the last frame, the audio
// still draining) and was lost: play() then showed "playing" past the end.
TEST(PreviewReviewFix, EndThatArrivesWhilePausedEndsOnPlay) {
  ControllerState s;
  s.state = PreviewState::Ready;
  s.audioPlayable = true;
  s.videoAttached = true;
  s.seekableEndUs = 5'000'000;
  auto step = [&](PreviewInputKind k, int64_t t) {
    PreviewInput in;
    in.kind = k;
    auto r = PlaybackController::Handle(s, in, t);
    EXPECT_TRUE(r.status.ok) << PreviewInputKindName(k);
    s = r.state;
    return r;
  };
  step(PreviewInputKind::Play, 0);
  step(PreviewInputKind::VideoEos, 5'000'000);
  step(PreviewInputKind::Pause, 5'000'000);
  EXPECT_EQ(s.state, PreviewState::Paused);
  step(PreviewInputKind::AudioEos, 5'000'000);
  EXPECT_EQ(s.state, PreviewState::Paused);
  // Play resumes the output, which plays out what it held; then the clip ends.
  step(PreviewInputKind::Play, 5'000'000);
  EXPECT_EQ(s.state, PreviewState::Playing);
  auto r = step(PreviewInputKind::AudioDrained, 5'000'000);
  EXPECT_EQ(s.state, PreviewState::Ended);
  bool ended = false;
  for (const auto& e : r.effects) ended |= e.kind == PreviewEffectKind::EmitEnded;
  EXPECT_TRUE(ended);
}

TEST(PreviewReviewFix, EndThatArrivedWhilePausedLoopsOnPlay) {
  ControllerState s;
  s.state = PreviewState::Paused;
  s.audioPlayable = true;
  s.loop = true;
  s.videoEos = true;
  s.audioEos = true;
  s.audioDrained = true;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = PlaybackController::Handle(s, in, 5'000'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
}

// R-4: StopPump (Release) joined while another thread restarted the pump
// (EnsurePump from a feed restart): the restart move-assigned a joinable
// std::thread, which terminates the process.
TEST(PreviewReviewFix, PumpRestartRacingStopNeverTerminates) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  for (int i = 0; i < 60; ++i) {
    auto player = std::make_shared<PreviewPlayer>("vprev_r4", entry, opts);
    player->EnsurePump();
    std::atomic<bool> stop{false};
    std::vector<std::thread> restarters;
    for (int t = 0; t < 3; ++t) {
      restarters.emplace_back([&] {
        while (!stop.load()) player->EnsurePump();
      });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    player->StopPump();
    stop.store(true);
    for (auto& th : restarters) th.join();
    // After the stop nothing may start a pump again.
    player->EnsurePump();
    player->StopPump();
  }
  VideoRegistry::Instance().Release(entry->id());
}

// R-7: nativeAttachSurface hands over one new reference of the window every
// time (ANativeWindow_fromSurface). The player keeps exactly one: attaching the
// window it already holds must give the extra reference back.
TEST(PreviewReviewFix, ReattachingTheSameWindowReleasesTheExtraReference) {
  int w1 = 0, w2 = 0;
  std::vector<int*> released;
  auto release = [&](int* w) { released.push_back(w); };
  int* held = nullptr;
  held = AdoptWindow(held, &w1, release);  // first attach: keep
  EXPECT_EQ(held, &w1);
  EXPECT_TRUE(released.empty());
  held = AdoptWindow(held, &w1, release);  // same surface again: drop the extra ref
  EXPECT_EQ(held, &w1);
  ASSERT_EQ(released.size(), 1u);
  EXPECT_EQ(released[0], &w1);
  held = AdoptWindow(held, &w2, release);  // another surface: drop the old one
  EXPECT_EQ(held, &w2);
  ASSERT_EQ(released.size(), 2u);
  EXPECT_EQ(released[1], &w1);
}

// R-5: the platform tells the registry the app went to the background (Android
// from onHostPause, iOS from the application notification): every Playing
// preview that asked for pauseOnBackground pauses, the others keep playing.
TEST(PreviewReviewFix, AppBackgroundPausesOnlyPreviewsThatAskedForIt) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  auto make = [&](bool pauseOnBackground) {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    opts.controller.pauseOnBackground = pauseOnBackground;
    auto p = PreviewRegistry::Instance().Create(entry, opts);
    EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
    EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
    EXPECT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
    return p;
  };
  auto pausing = make(true);
  auto staying = make(false);
  ASSERT_EQ(pausing->state().state, PreviewState::Playing);
  PreviewRegistry::Instance().NotifyAppBackground();
  EXPECT_EQ(pausing->state().state, PreviewState::Paused);
  EXPECT_EQ(staying->state().state, PreviewState::Playing);
  PreviewRegistry::Instance().Release(pausing->id());
  PreviewRegistry::Instance().Release(staying->id());
  VideoRegistry::Instance().Release(entry->id());
}

// iOS suspends an app without the `audio` background mode: there the previews
// that asked to keep playing hold too, and the return plays them on after a
// seek to where they held; the one that asked to pause stays paused.
TEST(PreviewReviewFix, ASuspendedAppHoldsEveryPreviewAndTheReturnRestoresTheirState) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  auto make = [&](bool pauseOnBackground) {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    opts.controller.pauseOnBackground = pauseOnBackground;
    auto p = PreviewRegistry::Instance().Create(entry, opts);
    EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
    EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
    EXPECT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
    return p;
  };
  auto pausing = make(true);
  auto keeping = make(false);
  PreviewRegistry::Instance().NotifyAppBackground(/*suspends=*/true);
  EXPECT_EQ(pausing->state().state, PreviewState::Paused);
  EXPECT_EQ(keeping->state().state, PreviewState::Paused);
  const uint64_t gen = keeping->state().gen;
  PreviewRegistry::Instance().NotifyAppForeground();
  EXPECT_EQ(pausing->state().state, PreviewState::Paused);
  // Without a view the seek's first frame is shown at once: playing again.
  EXPECT_EQ(keeping->state().state, PreviewState::Playing);
  EXPECT_EQ(keeping->state().gen, gen + 1) << "back through a seek (flush and feed)";
  PreviewRegistry::Instance().Release(pausing->id());
  PreviewRegistry::Instance().Release(keeping->id());
  VideoRegistry::Instance().Release(entry->id());
}
