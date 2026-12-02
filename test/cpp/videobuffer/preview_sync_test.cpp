#include "preview/FrameScheduler.h"
#include "preview/PlaybackClock.h"
#include "preview/PlaybackController.h"
#include "preview/PcmRing.h"
#include "preview/Renderers.h"
#include "preview/PreviewPlayer.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "synth.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

class FakeVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    (void)gen;
    if (display) {
      lastPts_ = pkt.ptsUs;
      ++stats_.rendered;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t gen) override {
    if (onEos) onEos(gen);
  }
  VideoRenderStats stats() const override { return stats_; }
  void Close() override {}
  int64_t lastPts_ = -1;
  VideoRenderStats stats_;
};

class FakeAudio : public IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override { playing_ = true; }
  void Pause() override { playing_ = false; }
  void Flush(uint64_t) override { queued_ = 0; }
  void SetVolume(float v) override { vol_ = v; }
  int64_t queuedFrames() const override { return queued_; }
  int Write(const float*, int frames, int64_t) override {
    queued_ += frames;
    return frames;
  }
  void Close() override { playing_ = false; }
  bool playing_ = false;
  float vol_ = 1;
  int64_t queued_ = 0;
};

}  // namespace

TEST(PreviewSync, SchedulerWithinOneFrame) {
  const int64_t frameDur = 33333;
  auto r = FrameScheduler::Decide(33333, 30000, 0, 16666666, frameDur);
  EXPECT_NE(r.decision, FrameDecision::Drop);
}

TEST(PreviewSync, MuteKeepsClock) {
  MonotonicClock c;
  c.SetNowNsForTest(0);
  c.SetRate(1, 0);
  c.SetNowNsForTest(50'000'000);
  const int64_t a = c.NowMediaUs();
  FakeAudio audio;
  audio.SetVolume(0);
  c.SetNowNsForTest(100'000'000);
  const int64_t b = c.NowMediaUs();
  EXPECT_GT(b, a);
}

TEST(PreviewSync, AudioFailureNoJump) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.audioPlayable = true;
  PreviewInput in;
  in.kind = PreviewInputKind::AudioFailed;
  auto r = PlaybackController::Handle(s, in, 123456);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  bool switched = false;
  for (const auto& e : r.effects) {
    if (e.kind == PreviewEffectKind::SwitchMonotonicClock) switched = true;
  }
  EXPECT_TRUE(switched);
}

TEST(PreviewSync, PadOnLateAudioTrimOverlap) {
  PcmRing ring;
  ring.Configure(1000, 1, 200);
  float a[10] = {};
  ASSERT_TRUE(ring.Write(a, 10, 0));
  float b[10] = {};
  int64_t pts = 0;
  ring.Read(b, 5, &pts);
  EXPECT_EQ(pts, 0);
}

namespace {

// Calls into a renderer after its view went away would touch a freed surface
// or layer: count them, and note when the player destroyed the renderer.
struct RendererProbe {
  std::atomic<int> callsAfterDetach{0};
  std::atomic<bool> detached{false};
  std::atomic<bool> destroyed{false};
  std::atomic<int> submits{0};
};

class ProbeVideo : public IVideoRenderer {
 public:
  explicit ProbeVideo(std::shared_ptr<RendererProbe> probe)
      : probe_(std::move(probe)) {}
  ~ProbeVideo() override { probe_->destroyed = true; }
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override {
    Touch();
    ++probe_->submits;
    return Status::Ok();
  }
  bool ReadyForMore() const override {
    Touch();
    return true;
  }
  void Flush(uint64_t) override { Touch(); }
  void SignalEos(uint64_t) override { Touch(); }
  void Drain(int64_t, int64_t, int64_t) override { Touch(); }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  void Touch() const {
    if (probe_->detached) ++probe_->callsAfterDetach;
  }
  std::shared_ptr<RendererProbe> probe_;
};

}  // namespace

TEST(PreviewPlayerSurface, DetachDropsRendererAndFeeder) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto player = std::make_shared<PreviewPlayer>("vprev_test", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);

  auto probe = std::make_shared<RendererProbe>();
  player->TakeVideoRenderer(std::make_unique<ProbeVideo>(probe));
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);
  for (int i = 0; i < 20 && probe->submits == 0; ++i) player->PumpOnce();
  ASSERT_GT(probe->submits.load(), 0) << "feeder never fed the renderer";

  // The view's layer is about to go away.
  player->DetachVideoRenderer();
  probe->detached = true;
  EXPECT_TRUE(probe->destroyed.load());
  for (int i = 0; i < 20; ++i) player->PumpOnce();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_EQ(probe->callsAfterDetach.load(), 0);

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewPlayerSurface, DetachReleasesDisplayLeaseSoASecondPreviewGetsIt) {
  using sherpa_onnx::codec::CodecArbiter;
  using sherpa_onnx::codec::ResourceClass;
  CodecArbiter::Instance().ResetForTest();
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto player = std::make_shared<PreviewPlayer>("vprev_lease", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  player->TakeVideoRenderer(std::make_unique<FakeVideo>());
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);

  // What AttachSurface does once a hardware decoder opened for the surface.
  auto lease = CodecArbiter::Instance().TryAcquire(
      ResourceClass::HwVideoDecodeDisplay, "vprev_lease");
  ASSERT_TRUE(lease.ok());
  player->SetDisplayLease(std::move(lease.value));
  EXPECT_TRUE(player->HoldsDisplayLease());
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeDisplay),
            1);

  // The view goes away: the decoder is closed, so its pool slot is free.
  player->DetachVideoRenderer();
  EXPECT_FALSE(player->HoldsDisplayLease());
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeDisplay),
            0);
  auto second = CodecArbiter::Instance().TryAcquire(
      ResourceClass::HwVideoDecodeDisplay, "vprev_second");
  EXPECT_TRUE(second.ok()) << "a second preview could not take the decoder";

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
  CodecArbiter::Instance().ResetForTest();
}

namespace {

// Shows its first frame on the first Drain and counts every Drain after that.
class FirstFrameVideo : public IVideoRenderer {
 public:
  explicit FirstFrameVideo(std::shared_ptr<std::atomic<int>> drainsAfterFirst)
      : drains_(std::move(drainsAfterFirst)) {}
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t gen) override {
    gen_ = gen;
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t gen) override {
    gen_ = gen;
    shown_ = false;
  }
  void SignalEos(uint64_t) override {}
  void Drain(int64_t, int64_t, int64_t) override {
    if (shown_) {
      ++*drains_;
    } else if (gen_ != 0 && onFirstFrameShown) {
      shown_ = true;
      onFirstFrameShown(gen_, 0);
    }
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  std::shared_ptr<std::atomic<int>> drains_;
  uint64_t gen_ = 0;
  bool shown_ = false;
};

}  // namespace

// A paused picture is not advanced: the frame after it is one frame early on a
// stopped clock, and the renderer would still show it.
TEST(PreviewPlayerSurface, PausedPictureIsNotDrainedUntilPlay) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto player = std::make_shared<PreviewPlayer>("vprev_pause_test", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);

  auto drains = std::make_shared<std::atomic<int>>(0);
  player->TakeVideoRenderer(std::make_unique<FirstFrameVideo>(drains));
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);
  for (int i = 0; i < 20; ++i) player->PumpOnce();
  ASSERT_EQ(player->state().state, PreviewState::Paused);
  EXPECT_EQ(drains->load(), 0) << "a frame was drained behind the shown one";

  player->Post({PreviewInputKind::Play}, 0);
  for (int i = 0; i < 5; ++i) player->PumpOnce();
  EXPECT_GT(drains->load(), 0);

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

namespace {

/**
 * A view that queues a few compressed frames and shows them by the clock
 * itself (as a sample buffer display layer): full after `capacity` packets.
 */
class QueueingVideo : public IVideoRenderer {
 public:
  QueueingVideo(int capacity, int64_t pumpUs) : capacity_(capacity), pumpUs_(pumpUs) {}
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t gen) override {
    gen_ = gen;
    ++queued_;
    return Status::Ok();
  }
  bool ReadyForMore() const override { return queued_ < capacity_; }
  void Flush(uint64_t gen) override {
    gen_ = gen;
    queued_ = 0;
    shown_ = false;
  }
  void SignalEos(uint64_t) override {}
  void Drain(int64_t, int64_t, int64_t) override {
    if (!shown_ && gen_ != 0 && onFirstFrameShown) {
      shown_ = true;
      onFirstFrameShown(gen_, 0);
    }
  }
  int64_t PlayingPumpIntervalUs() const override { return pumpUs_; }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  int capacity_;
  int64_t pumpUs_;
  int queued_ = 0;
  uint64_t gen_ = 0;
  bool shown_ = false;
};

}  // namespace

// A picture-only preview whose view queues the frames itself paces its pump
// by the renderer; the others keep half a frame. Rounds that feed stay busy.
TEST(PreviewPlayerSurface, ARendererThatQueuesTheFramesSetsThePlayingPumpPace) {
  for (const int64_t pace : {int64_t{0}, int64_t{50'000}}) {
    SCOPED_TRACE("renderer pace " + std::to_string(pace));
    auto src = std::make_unique<MemoryPacketSource>();
    test::FillIpp(src.get(), 30, 15, false);
    auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
    ASSERT_TRUE(entry);
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    auto player = std::make_shared<PreviewPlayer>("vprev_pump_pace_test", entry, opts);
    ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
    ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
    player->TakeVideoRenderer(std::make_unique<QueueingVideo>(4, pace));
    PreviewInput attached;
    attached.kind = PreviewInputKind::SurfaceAttached;
    player->Post(attached, 0);
    player->Post({PreviewInputKind::Play}, 0);
    // The queue fills within the first rounds; then the rounds feed nothing.
    for (int i = 0; i < 20; ++i) player->PumpOnce();
    ASSERT_EQ(player->state().state, PreviewState::Playing);
    if (pace > 0) {
      EXPECT_EQ(player->pumpIntervalUs(), pace);
    } else {
      EXPECT_GT(player->pumpIntervalUs(), 5'000);
      EXPECT_LE(player->pumpIntervalUs(), 16'000) << "half a frame at most";
    }
    player->Post({PreviewInputKind::Release}, 0);
    player.reset();
    VideoRegistry::Instance().Release(entry->id());
  }
}

namespace {

// The player's own host clock: the fake output's timestamps are compared with
// the times the player reads from it. std::chrono::steady_clock is another
// clock on macOS (it counts the time the Mac slept; mach_absolute_time does
// not), which put the whole sleep time of the machine into the readout.
int64_t TestNowNs() { return HostMonotonicNs(); }

/** `"key":<number>` of a JSON object (-1 when absent). */
double JsonNumber(const std::string& json, const std::string& key) {
  const size_t at = json.find("\"" + key + "\":");
  if (at == std::string::npos) return -1;
  return std::atof(json.c_str() + at + key.size() + 3);
}

/**
 * An output that plays in real time: it holds up to 0.2 s of what was
 * written, its timestamps are the frames it played until now, a pause stops
 * them, a flush starts over at 0 (as an AudioTrack does).
 */
class RealTimeOutput : public IAudioRenderer {
 public:
  static constexpr int kRate = 48000;
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override {
    std::lock_guard<std::mutex> l(mu_);
    if (playing_) return;
    playing_ = true;
    startNs_ = TestNowNs();
    base_ = played_;
  }
  void Pause() override {
    std::lock_guard<std::mutex> l(mu_);
    played_ = PlayedLocked();
    playing_ = false;
  }
  void Flush(uint64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    written_ = played_ = base_ = 0;
    startNs_ = TestNowNs();
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    const int64_t room = PlayedLocked() + kRate / 5 - written_;
    const int n = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(frames, room)));
    written_ += n;
    return n;
  }
  void Close() override {}
  bool Timestamp(int64_t* framePosition, int64_t* nanoTime) override {
    std::lock_guard<std::mutex> l(mu_);
    *framePosition = PlayedLocked();
    *nanoTime = TestNowNs();
    return true;
  }
  int64_t HeadPosition() override {
    std::lock_guard<std::mutex> l(mu_);
    return PlayedLocked();
  }
  int64_t FramesWritten() override {
    std::lock_guard<std::mutex> l(mu_);
    return written_;
  }

 private:
  int64_t PlayedLocked() const {
    if (!playing_) return played_;
    const int64_t p = base_ + (TestNowNs() - startNs_) * kRate / 1'000'000'000LL;
    return std::min(p, written_);
  }
  mutable std::mutex mu_;
  bool playing_ = false;
  int64_t startNs_ = 0;
  int64_t base_ = 0;
  int64_t played_ = 0;
  int64_t written_ = 0;
};

/** Silence for `totalFrames` frames, then the end of the sound. */
class ShortSound : public IPcmProvider {
 public:
  explicit ShortSound(int64_t totalFrames) : total_(totalFrames) {}
  int sampleRate() const override { return RealTimeOutput::kRate; }
  int channels() const override { return 1; }
  void Seek(int64_t tUs) override { next_ = tUs * RealTimeOutput::kRate / 1'000'000; }
  int Render(float* out, int frames, int64_t* ptsUs) override {
    if (ptsUs) *ptsUs = next_ * 1'000'000 / RealTimeOutput::kRate;
    const int n = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(frames, total_ - next_)));
    std::fill(out, out + n, 0.f);
    next_ += n;
    return n;
  }

 private:
  int64_t total_;
  int64_t next_ = 0;
};

/**
 * A picture shown at the player's clock: the first frame of every start at
 * once, then one frame per drain presented now with the clock's time as its
 * content time (so the A/V offset is the audio against that clock).
 */
class ClockPicture : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t gen) override {
    if (gen != gen_) {
      gen_ = gen;
      first_ = true;
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t gen) override {
    gen_ = gen;
    first_ = true;
  }
  void SignalEos(uint64_t) override {}
  void Drain(int64_t clockUs, int64_t nowNs, int64_t) override {
    if (first_) {
      first_ = false;
      if (onFirstFrameShown) onFirstFrameShown(gen_, std::max<int64_t>(1, clockUs));
      return;
    }
    if (onFramePresented) onFramePresented(gen_, clockUs, nowNs);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  uint64_t gen_ = 0;
  bool first_ = false;
};

template <class Cond>
bool WaitFor(Cond cond, int ms) {
  const int64_t end = TestNowNs() + int64_t{ms} * 1'000'000;
  while (!cond() && TestNowNs() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return cond();
}

}  // namespace

// S1 readout: a clip whose picture runs on after its sound (the tail). Paused
// there and played again, the readout measured the picture against the audio
// output's last timestamp from before the pause, extrapolated over the pause:
// +600 ms for every frame of the tail, though no sound plays there.
TEST(PreviewSyncReadout, TheTailAfterTheSoundIsNotMeasuredAgainstAStaleTimestamp) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 150, 15, false);  // 5 s of picture
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto player = std::make_shared<PreviewPlayer>("vprev_sync_tail", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  player->TakeAudioRenderer(std::make_unique<RealTimeOutput>());
  player->TakeVideoRenderer(std::make_unique<ClockPicture>());
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);
  // 1.8 s of sound: after the 1.5 s hold-off of a start there is sound to measure.
  ASSERT_TRUE(
      player->SetAudioProvider(std::make_shared<ShortSound>(RealTimeOutput::kRate * 9 / 5)).ok);
  ASSERT_TRUE(WaitFor(
      [&] {
        return player->state().state == PreviewState::Paused ||
               player->state().state == PreviewState::Ready;
      },
      2000))
      << PreviewStateName(player->state().state);
  player->Post({PreviewInputKind::Play}, player->state().positionUs);
  ASSERT_TRUE(WaitFor(
      [&] { return player->state().audioEos && player->state().positionUs > 2'100'000; }, 4000))
      << "the sound did not end: " << player->state().positionUs;
  const std::string withSound = player->SyncJson();
  ASSERT_GT(JsonNumber(withSound, "frames"), 5) << withSound;
  EXPECT_LT(JsonNumber(withSound, "maxAbsMs"), 40) << withSound;
  // Pause in the tail, then play on.
  player->Post({PreviewInputKind::Pause}, player->state().positionUs);
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  player->Post({PreviewInputKind::Play}, player->state().positionUs);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const std::string after = player->SyncJson();
  EXPECT_LT(JsonNumber(after, "maxAbsMs"), 40) << after;
  player->StopPump();
  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

// X-12: iOS opens the audio output of a composition (and its clock) after
// `setComposition`, while the pump runs: the clock and the output are swapped
// under the player's lock, never under a pump that reads them (the thread
// sanitizer build reports the race; without it a freed clock may be read).
TEST(PreviewPlayerSurface, TheClockAndTheAudioOutputAreSwappedUnderThePlayersLock) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 300, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_TRUE(entry);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto player = std::make_shared<PreviewPlayer>("vprev_swap_clock", entry, opts);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  player->TakeVideoRenderer(std::make_unique<ClockPicture>());
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);
  player->Post({PreviewInputKind::Play}, 0);
  player->EnsurePump();
  for (int i = 0; i < 300; ++i) {
    player->SetClock(std::make_unique<MonotonicClock>());
    if (i % 50 == 0) player->TakeAudioRenderer(std::make_unique<RealTimeOutput>());
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  player->StopPump();
  EXPECT_NE(player->clock(), nullptr);
  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}
