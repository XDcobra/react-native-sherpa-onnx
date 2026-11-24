#include "preview/FrameScheduler.h"
#include "preview/PlaybackClock.h"
#include "preview/PlaybackController.h"
#include "preview/PcmRing.h"
#include "preview/Renderers.h"
#include "preview/PreviewPlayer.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "synth.h"

#include <atomic>
#include <chrono>
#include <memory>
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
