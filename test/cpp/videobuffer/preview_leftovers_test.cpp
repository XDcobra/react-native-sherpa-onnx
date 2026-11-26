// A view attached to a live buffer before it has its codec config waits for
// it; a realtime ingest delivers in real time with B-frames; a preview with
// sound holds at a stalled producer and plays on in real time; a failed sound
// output leaves the clock where the play state says and the snapshot says so;
// underruns are counted; iOS counts late and dropped frames.
#include "VideoRegistry.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "preview/LateFrameCounter.h"
#include "preview/PlaybackClock.h"
#include "preview/PreviewOptions.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "synth.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

constexpr int64_t kFrameUs = 33333;

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

int64_t HostNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Events {
  std::mutex mu;
  std::vector<std::pair<std::string, std::string>> all;
  int Count(const std::string& t) {
    std::lock_guard<std::mutex> l(mu);
    int n = 0;
    for (const auto& e : all) n += e.first == t;
    return n;
  }
  std::string Last(const std::string& t) {
    std::lock_guard<std::mutex> l(mu);
    for (auto it = all.rbegin(); it != all.rend(); ++it) {
      if (it->first == t) return it->second;
    }
    return {};
  }
  bool WaitFor(const std::string& t, int ms) {
    const int64_t until = HostNs() + static_cast<int64_t>(ms) * 1'000'000;
    while (HostNs() < until) {
      if (Count(t) > 0) return true;
      SleepMs(5);
    }
    return Count(t) > 0;
  }
};

std::shared_ptr<Events> Listen() {
  auto ev = std::make_shared<Events>();
  PreviewRegistry::Instance().SetEventSink(
      [ev](const std::string& type, const std::string&, const std::string& json) {
        std::lock_guard<std::mutex> l(ev->mu);
        ev->all.emplace_back(type, json);
      });
  return ev;
}

std::string Field(const std::string& json, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  const auto pos = json.find(k);
  if (pos == std::string::npos) return {};
  const auto end = json.find_first_of(",}", pos + k.size());
  return json.substr(pos + k.size(), end - pos - k.size());
}

/** The audio object of a snapshot. */
std::string AudioOf(const std::string& snap) {
  const auto pos = snap.find("\"audio\":{");
  if (pos == std::string::npos) return {};
  return snap.substr(pos, snap.find('}', pos) - pos + 1);
}

// ---- a view attached before the codec config ----

const std::vector<uint8_t> kConfig = {0, 0, 0, 1, 0x67, 0x42, 0, 0x1e,
                                      0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80};

/**
 * A renderer like the platforms': it cannot configure without the stream's
 * codec config (a format description, a MediaCodec csd) and takes no packet
 * unconfigured. Configured, it shows the first displayable packet of a run.
 */
class ConfigNeedingVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo& track) override {
    if (track.codecConfig.empty()) {
      return Status::Fail(kErrDecoderUnavailable, "format desc");
    }
    configured_ = true;
    return Status::Ok();
  }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    if (!configured_) return Status::Fail(kErrDecoderUnavailable, "not configured");
    ++submitted;
    if (display && gen != shownGen_) {
      shownGen_ = gen;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t gen) override {
    if (onEos) onEos(gen);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  int submitted = 0;

 private:
  bool configured_ = false;
  uint64_t shownGen_ = 0;
};

/** The platform side of an attach: what it was asked to make, and with which track. */
struct Factory {
  std::mutex mu;
  int calls = 0;
  VideoTrackInfo lastTrack;
  VideoRendererFactory Make() {
    return [this](const VideoTrackInfo& track,
                  Status* st) -> std::unique_ptr<IVideoRenderer> {
      {
        std::lock_guard<std::mutex> l(mu);
        ++calls;
        lastTrack = track;
      }
      auto r = std::make_unique<ConfigNeedingVideo>();
      *st = r->Configure(track);
      if (!st->ok) return nullptr;
      return r;
    };
  }
  int Calls() {
    std::lock_guard<std::mutex> l(mu);
    return calls;
  }
};

std::shared_ptr<LiveVideoEntry> EmptyLive() {
  LiveVideoOptions opts;
  opts.ringSeconds = 10;
  opts.spool.mode = SpoolRetentionMode::None;
  return LiveVideoEntry::Create(opts, "/tmp");
}

void AppendFrames(LiveVideoEntry* e, int from, int to) {
  for (int i = from; i < to; ++i) {
    const int64_t pts = static_cast<int64_t>(i) * kFrameUs;
    auto p = FakeDecoderBackend::MakePacket(i, pts, pts, i % 30 == 0 ? kSampleKey : 0);
    ASSERT_TRUE(e->AppendPacket(p).ok);
  }
}

void GiveConfig(LiveVideoEntry* e) {
  VideoTrackInfo t = test::DefaultTrack();
  ASSERT_TRUE(e->SetCodecConfig(VideoCodec::H264, kConfig, t).ok);
}

PreviewPlayerOptions LiveNoSound() {
  PreviewPlayerOptions o;
  o.audioDecision = AudioDecision::Absent;
  o.controller.isLive = true;
  o.controller.liveStartAtEdge = false;
  return o;
}

std::shared_ptr<PreviewPlayer> Prepared(std::shared_ptr<VideoEntry> entry,
                                        PreviewPlayerOptions opts, const char* id,
                                        bool pumpThread) {
  auto p = std::make_shared<PreviewPlayer>(id, std::move(entry), std::move(opts));
  if (!pumpThread) p->StopPump();
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  return p;
}

void Pump(PreviewPlayer* p, int n) {
  for (int i = 0; i < n; ++i) p->PumpOnce();
}

void Done(const std::shared_ptr<PreviewPlayer>& p) {
  p->StopPump();
  p->Post({PreviewInputKind::Release}, 0);
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

}  // namespace

TEST(PreviewEarlyView, AViewAttachedBeforeTheCodecConfigShowsTheFirstFrameWhenItArrives) {
  auto ev = Listen();
  auto live = EmptyLive();
  auto p = Prepared(live, LiveNoSound(), "vprev_early_view", false);
  Factory f;
  const Status st = p->AttachVideo(f.Make());
  EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  Pump(p.get(), 5);
  EXPECT_NE(p->state().state, PreviewState::Error);
  EXPECT_EQ(ev->Count("error"), 0);
  // The producer's first packets: the config, then frames.
  GiveConfig(live.get());
  AppendFrames(live.get(), 0, 30);
  Pump(p.get(), 5);
  EXPECT_GE(f.Calls(), 1);
  EXPECT_EQ(f.lastTrack.codecConfig, kConfig) << "made for the stream's config";
  EXPECT_TRUE(p->state().videoAttached);
  EXPECT_EQ(p->state().state, PreviewState::Paused);
  EXPECT_GE(ev->Count("firstFrameRendered"), 1);
  EXPECT_EQ(ev->Count("error"), 0);
  // It plays on with the picture.
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  Pump(p.get(), 3);
  EXPECT_EQ(p->state().state, PreviewState::Playing);
  Done(p);
}

TEST(PreviewEarlyView, TheWaitingViewDoesNotNeedASeekOrPlayToStart) {
  // With the pump thread and no sound: nothing else would pump the player.
  auto ev = Listen();
  auto live = EmptyLive();
  auto p = Prepared(live, LiveNoSound(), "vprev_early_view_thread", true);
  Factory f;
  ASSERT_TRUE(p->AttachVideo(f.Make()).ok);
  SleepMs(50);
  GiveConfig(live.get());
  AppendFrames(live.get(), 0, 30);
  EXPECT_TRUE(ev->WaitFor("firstFrameRendered", 2000));
  EXPECT_TRUE(p->state().videoAttached);
  EXPECT_EQ(ev->Count("error"), 0);
  Done(p);
}

TEST(PreviewEarlyView, ADetachWhileWaitingDropsTheView) {
  auto ev = Listen();
  auto live = EmptyLive();
  auto p = Prepared(live, LiveNoSound(), "vprev_early_detach", false);
  Factory f;
  ASSERT_TRUE(p->AttachVideo(f.Make()).ok);
  const int before = f.Calls();
  p->DetachVideoRenderer();
  GiveConfig(live.get());
  AppendFrames(live.get(), 0, 30);
  Pump(p.get(), 5);
  EXPECT_EQ(f.Calls(), before) << "no renderer for a view that went away";
  EXPECT_FALSE(p->state().videoAttached);
  EXPECT_EQ(ev->Count("firstFrameRendered"), 0);
  Done(p);
}

TEST(PreviewEarlyView, ABufferThatFinishesWithoutAConfigEndsTheWait) {
  auto ev = Listen();
  auto live = EmptyLive();
  auto p = Prepared(live, LiveNoSound(), "vprev_early_finish", false);
  Factory f;
  ASSERT_TRUE(p->AttachVideo(f.Make()).ok);
  ASSERT_TRUE(live->Finish().ok);
  Pump(p.get(), 5);
  EXPECT_EQ(f.Calls(), 0) << "nothing to make a renderer for";
  EXPECT_NE(p->state().state, PreviewState::Error);
  EXPECT_EQ(ev->Count("error"), 0);
  Done(p);
}

TEST(PreviewEarlyView, AnOfflineClipMakesItsRendererAtOnce) {
  auto ev = Listen();
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 30, 15, false);
  auto entry = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  PreviewPlayerOptions o;
  o.audioDecision = AudioDecision::Absent;
  auto p = Prepared(entry, o, "vprev_offline_attach", false);
  int calls = 0;
  ASSERT_TRUE(p->AttachVideo([&](const VideoTrackInfo&, Status* st) {
                 ++calls;
                 *st = Status::Ok();
                 return std::make_unique<ConfigNeedingVideo>();
               }).ok);
  EXPECT_EQ(calls, 1);
  EXPECT_TRUE(p->state().videoAttached);
  Done(p);
  VideoRegistry::Instance().Release(entry->id());
}

// ---- a realtime ingest delivers in real time ----

TEST(LiveIngestPacing, ARealtimeIngestWithBFramesTakesTheClipsDuration) {
  // 5 s, 30 fps, B-frames: decode order is not presentation order.
  LiveVideoOptions opts;
  opts.ringSeconds = 30;
  opts.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(opts);
  ASSERT_TRUE(r.ok());
  auto live = r.value;
  LiveIngestOptions rt;
  rt.pacing = IngestPacing::Realtime;
  rt.includeAudio = false;
  const int64_t t0 = HostNs();
  const Status st = LiveIngest::Run(Fixture("h264_720p_5s_b.mp4").c_str(), live.get(), rt);
  const double ms = (HostNs() - t0) / 1e6;
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(live->Info().frameCount, 150);
  // The last frame is due 4967 ms after the first.
  EXPECT_GT(ms, 4800.0);
  EXPECT_LT(ms, 5400.0) << "slower than real time";
  VideoRegistry::Instance().Release(live->id());
}

// ---- a failed sound output ----

namespace {

/**
 * An output that plays in real time (at most 250 ms ahead), holds when
 * paused; `failNext` fails the next write as a dead AudioTrack does. It counts
 * what reaches it after it was closed.
 */
class TestOut : public IAudioRenderer {
 public:
  Status Open(int sampleRate, int) override {
    std::lock_guard<std::mutex> l(mu_);
    rate_ = sampleRate;
    return Status::Ok();
  }
  void Start() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    playing_ = true;
    if (closed_) ++callsAfterClose_;
  }
  void Pause() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    playing_ = false;
  }
  void Flush(uint64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    written_ = head_ = 0;
    playing_ = false;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override {
    std::function<void(Status)> fail;
    {
      std::lock_guard<std::mutex> l(mu_);
      if (closed_) {
        ++callsAfterClose_;
        return 0;
      }
      Advance();
      if (failNext) {
        failNext = false;
        fail = onFailed;
      } else {
        if (rate_ / 4 - (written_ - head_) < frames) return 0;
        written_ += frames;
        return frames;
      }
    }
    // As the platform renderers do: on the feeder's stack.
    if (fail) fail(Status::Fail(kErrPreviewAudioOutputFailed, "AudioTrack.write"));
    return -1;
  }
  void Close() override {
    std::lock_guard<std::mutex> l(mu_);
    closed_ = true;
  }
  int64_t HeadPosition() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_;
  }
  int64_t FramesWritten() override {
    std::lock_guard<std::mutex> l(mu_);
    return written_;
  }
  bool PlayedOut() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_ >= written_;
  }
  int64_t UnderrunCount() override { return ownCount.load(); }

  std::atomic<bool> failNext{false};
  /** What the output reports itself (-1: it has no count of its own). */
  std::atomic<int64_t> ownCount{-1};
  int callsAfterClose() {
    std::lock_guard<std::mutex> l(mu_);
    return callsAfterClose_;
  }

 private:
  void Advance() {
    const int64_t now = HostNs();
    if (lastNs_ != 0 && playing_) {
      carry_ += (now - lastNs_) * rate_;
      const int64_t f = carry_ / 1'000'000'000LL;
      carry_ -= f * 1'000'000'000LL;
      head_ = std::min(written_, head_ + f);
    }
    lastNs_ = now;
  }
  std::mutex mu_;
  bool playing_ = false;
  bool closed_ = false;
  int callsAfterClose_ = 0;
  int rate_ = 48000;
  int64_t written_ = 0, head_ = 0, lastNs_ = 0, carry_ = 0;
};

/** A clock the test can tell apart; it keeps time without sound when asked to. */
class KeepingClock : public IPlaybackClock {
 public:
  int64_t NowMediaUs() override { return inner_.NowMediaUs(); }
  void SetRate(double rate, int64_t atMediaUs) override {
    rate_ = rate;
    inner_.SetRate(rate, atMediaUs);
  }
  bool audioMastered() const override { return false; }
  bool ContinueWithoutAudio(double rate, int64_t atMediaUs) override {
    continued = true;
    SetRate(rate, atMediaUs);
    return true;
  }
  bool continued = false;
  double rate_ = 0;

 private:
  MonotonicClock inner_;
};

struct AudioPreview {
  std::shared_ptr<VideoEntry> entry;
  std::shared_ptr<PreviewPlayer> player;
  TestOut* out = nullptr;
};

/** An offline clip with sound, no view, paused at `atUs` (the pump thread runs). */
AudioPreview PausedWithSound(const char* id, int64_t atUs,
                             const char* clip = "av_h264_aac.mp4",
                             std::unique_ptr<IPlaybackClock> clock = nullptr,
                             int64_t faultAfterMs = 0) {
  AudioPreview a;
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(clip));
  EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
  a.entry = opened.value;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.testAudioOutputFailAfterMs = faultAfterMs;
  a.player = std::make_shared<PreviewPlayer>(id, a.entry, opts);
  if (clock) a.player->SetClock(std::move(clock));
  auto out = std::make_unique<TestOut>();
  a.out = out.get();
  a.player->TakeAudioRenderer(std::move(out));
  EXPECT_TRUE(a.player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(a.player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = atUs;
  seek.mode = SeekMode::Accurate;
  EXPECT_TRUE(a.player->Post(seek, 0).status.ok);
  EXPECT_EQ(a.player->state().state, PreviewState::Paused);
  return a;
}

void Release(AudioPreview& a) {
  Done(a.player);
  a.player.reset();
  VideoRegistry::Instance().Release(a.entry->id());
}

}  // namespace

TEST(PreviewAudioFailure, AFailureWhilePausedKeepsTheClockStill) {
  auto ev = Listen();
  auto a = PausedWithSound("vprev_fail_paused", 1'000'000);
  SleepMs(100);  // the feeder fills the paused output
  a.out->failNext = true;
  ASSERT_TRUE(ev->WaitFor("audioUnavailable", 1000));
  SleepMs(20);
  const int64_t pos0 = a.player->state().positionUs;
  const int64_t clock0 = a.player->clock()->NowMediaUs();
  SleepMs(300);
  EXPECT_EQ(a.player->state().state, PreviewState::Paused);
  EXPECT_EQ(a.player->state().positionUs, pos0) << "the position moved while paused";
  EXPECT_EQ(a.player->clock()->NowMediaUs(), clock0) << "the clock runs while paused";
  EXPECT_EQ(pos0, 1'000'000);
  // Play: on the wall clock, from where it was.
  ASSERT_TRUE(a.player->Post({PreviewInputKind::Play}, pos0).status.ok);
  SleepMs(300);
  const int64_t moved = a.player->state().positionUs - pos0;
  EXPECT_GT(moved, 200'000);
  EXPECT_LT(moved, 450'000);
  Release(a);
}

TEST(PreviewAudioFailure, TheSnapshotSaysTheOutputFailed) {
  auto ev = Listen();
  auto a = PausedWithSound("vprev_fail_snapshot", 0);
  EXPECT_NE(AudioOf(a.player->SnapshotJson()).find("\"status\":\"playing\""),
            std::string::npos);
  a.out->failNext = true;
  ASSERT_TRUE(ev->WaitFor("audioUnavailable", 1000));
  SleepMs(20);
  const std::string audio = AudioOf(a.player->SnapshotJson());
  EXPECT_NE(audio.find("\"status\":\"unavailable\""), std::string::npos) << audio;
  EXPECT_NE(audio.find("\"reason\":\"outputFailed\""), std::string::npos) << audio;
  EXPECT_NE(audio.find("\"code\":\"VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED\""),
            std::string::npos)
      << audio;
  EXPECT_NE(audio.find("\"codec\":\"aac\""), std::string::npos) << audio;
  Release(a);
}

TEST(PreviewAudioFailure, TheFailedOutputIsNotUsedAfterItWasClosed) {
  auto ev = Listen();
  auto a = PausedWithSound("vprev_fail_closed", 0);
  ASSERT_TRUE(a.player->Post({PreviewInputKind::Play}, 0).status.ok);
  SleepMs(100);
  a.out->failNext = true;
  ASSERT_TRUE(ev->WaitFor("audioUnavailable", 1000));
  // Pause, seek and play again: none of it may reach the closed output.
  a.player->Post({PreviewInputKind::Pause}, a.player->state().positionUs);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 2'000'000;
  a.player->Post(seek, a.player->state().positionUs);
  a.player->Post({PreviewInputKind::Play}, a.player->state().positionUs);
  SleepMs(200);
  EXPECT_EQ(a.out->callsAfterClose(), 0);
  EXPECT_EQ(a.player->state().state, PreviewState::Playing);
  Release(a);
}

TEST(PreviewAudioFailure, AClockThatKeepsTimeWithoutSoundIsKept) {
  // iOS: the synchronizer keeps time without its audio renderer, and the
  // display layer stays on its timebase.
  auto ev = Listen();
  auto clock = std::make_unique<KeepingClock>();
  KeepingClock* c = clock.get();
  auto a = PausedWithSound("vprev_fail_keep_clock", 500'000, "av_h264_aac.mp4",
                           std::move(clock));
  a.out->failNext = true;
  ASSERT_TRUE(ev->WaitFor("audioUnavailable", 1000));
  SleepMs(20);
  if (a.player->clock() != c) {
    ADD_FAILURE() << "replaced";
    Release(a);
    return;
  }
  EXPECT_TRUE(c->continued);
  EXPECT_EQ(c->rate_, 0) << "paused: it stays stopped";
  EXPECT_EQ(c->NowMediaUs(), 500'000);
  Release(a);
}

TEST(PreviewTestFaults, TheCreateOptionFailsTheOutputAfterItsTime) {
  VideoBufferInfo info;
  info.audio = AudioTrackInfo{};
  info.audio->codec = AudioCodec::Aac;
  info.audio->decodable = true;
  const PreviewPlayerOptions o = ParsePreviewCreateOptions(
      R"({"audio":{"source":"track"},"__testFaults":{"audioOutputFailAfterMs":150}})",
      info);
  EXPECT_EQ(o.testAudioOutputFailAfterMs, 150);
  EXPECT_EQ(ParsePreviewCreateOptions("{}", info).testAudioOutputFailAfterMs, 0);
  auto ev = Listen();
  auto a = PausedWithSound("vprev_fault", 0, "av_h264_aac.mp4", nullptr, 150);
  EXPECT_EQ(ev->Count("audioUnavailable"), 0);
  ASSERT_TRUE(ev->WaitFor("audioUnavailable", 1000));
  const std::string e = ev->Last("audioUnavailable");
  EXPECT_EQ(Field(e, "reason"), "\"outputFailed\"") << e;
  EXPECT_EQ(a.player->state().state, PreviewState::Paused);
  Release(a);
}

// ---- underruns ----

TEST(PreviewUnderruns, AnOutputThatRunsDryWhilePlayingCounts) {
  // A buffer that still records whose sound ends at 1.5 s while its picture
  // goes on: the output plays out what it has and runs dry.
  auto ev = Listen();
  LiveVideoOptions lo;
  lo.ringSeconds = 30;
  lo.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(lo);
  ASSERT_TRUE(r.ok());
  auto live = r.value;
  LiveIngestOptions fast;
  fast.includeAudio = true;
  ASSERT_TRUE(LiveIngest::Run(Fixture("av_shortaudio_h264_aac.mp4").c_str(), live.get(), fast).ok);
  ASSERT_NE(live->audioTrack(), nullptr);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = false;
  auto p = std::make_shared<PreviewPlayer>("vprev_underrun", live, opts);
  auto out = std::make_unique<TestOut>();
  p->TakeAudioRenderer(std::move(out));
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
  SleepMs(2300);
  const std::string snap = p->SnapshotJson();
  EXPECT_GE(std::atoll(Field(snap, "audioUnderruns").c_str()), 1) << snap;
  EXPECT_LE(std::atoll(Field(snap, "audioUnderruns").c_str()), 2) << snap;
  Done(p);
  p.reset();
  VideoRegistry::Instance().Release(live->id());
}

TEST(PreviewUnderruns, ACleanRunCountsNone) {
  auto ev = Listen();
  auto a = PausedWithSound("vprev_underrun_clean", 0);
  ASSERT_TRUE(a.player->Post({PreviewInputKind::Play}, 0).status.ok);
  SleepMs(700);
  a.player->Post({PreviewInputKind::Pause}, a.player->state().positionUs);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 4'200'000;
  a.player->Post(seek, a.player->state().positionUs);
  a.player->Post({PreviewInputKind::Play}, a.player->state().positionUs);
  ASSERT_TRUE(ev->WaitFor("ended", 3000));
  const std::string snap = a.player->SnapshotJson();
  EXPECT_EQ(Field(snap, "audioUnderruns"), "0") << snap;
  Release(a);
}

TEST(PreviewUnderruns, AnOutputsOwnCountIsReported) {
  auto ev = Listen();
  auto a = PausedWithSound("vprev_underrun_own", 0);
  a.out->ownCount = 3;
  ASSERT_TRUE(a.player->Post({PreviewInputKind::Play}, 0).status.ok);
  SleepMs(250);
  const std::string snap = a.player->SnapshotJson();
  EXPECT_EQ(Field(snap, "audioUnderruns"), "3") << snap;
  Release(a);
}

// ---- a stalled producer with sound: hold, play on, real-time speed after ----

TEST(LiveAudioStall, APreviewWithSoundHoldsAtTheStallAndPlaysOnInRealTime) {
  // The picture stalls 1 s at 2 s (that frame lasts 1 s); the sound goes on
  // with continuing timestamps once the producer delivers again.
  LiveVideoOptions lo;
  lo.ringSeconds = 30;
  lo.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(lo);
  ASSERT_TRUE(r.ok());
  auto live = r.value;
  LiveIngestOptions rt;
  rt.pacing = IngestPacing::Realtime;
  rt.includeAudio = true;
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run(Fixture("av_stall_h264_aac.mp4").c_str(), live.get(), rt);
  });
  SleepMs(400);
  ASSERT_NE(live->audioTrack(), nullptr);
  std::mutex mu;
  std::vector<std::pair<std::string, double>> states;
  PreviewRegistry::Instance().SetEventSink(
      [&](const std::string& type, const std::string&, const std::string& json) {
        if (type != "stateChanged") return;
        std::lock_guard<std::mutex> l(mu);
        states.emplace_back(Field(json, "state"),
                            std::atof(Field(json, "positionMs").c_str()));
      });
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = true;
  opts.controller.liveTargetLatencyUs = 50'000;
  auto p = std::make_shared<PreviewPlayer>("vprev_audio_stall", live, opts);
  p->TakeAudioRenderer(std::make_unique<TestOut>());
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, p->state().positionUs).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  double maxPastEdgeMs = -1e9;
  struct Sample {
    int64_t ns;
    double pos;
    std::string state;
  };
  std::vector<Sample> samples;
  const int64_t until = HostNs() + 4'500'000'000LL;
  while (HostNs() < until) {
    SleepMs(20);
    const std::string snap = p->SnapshotJson();
    const double pos = std::atof(Field(snap, "positionMs").c_str());
    maxPastEdgeMs = std::max(maxPastEdgeMs, pos - live->LiveEdgeUs() / 1000.0);
    samples.push_back({HostNs(), pos, Field(snap, "state")});
  }
  ASSERT_TRUE(live->Finish().ok);
  EXPECT_TRUE(run.get().ok);
  Done(p);
  double heldAt = -1;
  std::string seq;
  {
    std::lock_guard<std::mutex> l(mu);
    for (const auto& s : states) {
      seq += s.first + "@" + std::to_string(static_cast<int>(s.second)) + " ";
      // The hold at the stall (one at the start, 50 ms behind the edge, may come first).
      if (s.first == "\"buffering\"" && heldAt < 0 && s.second >= 1900.0) {
        heldAt = s.second;
      }
    }
  }
  EXPECT_GE(heldAt, 1900.0) << "held at the stalled frame: " << seq;
  EXPECT_LE(heldAt, 2034.0) << seq;
  EXPECT_LE(maxPastEdgeMs, 34.0) << "never past the edge by more than a frame";
  // The speed after it played on: from the first sample playing past the
  // stall to the last one.
  const Sample* from = nullptr;
  for (const auto& s : samples) {
    if (s.state == "\"playing\"" && s.pos > 2100) {
      from = &s;
      break;
    }
  }
  std::string trace;
  for (size_t i = 0; i < samples.size(); i += 5) {
    trace += std::to_string((samples[i].ns - samples[0].ns) / 1000000) + "ms:" +
             std::to_string(static_cast<int>(samples[i].pos)) + samples[i].state + " ";
  }
  ASSERT_NE(from, nullptr) << "it played on past the stall: " << seq << trace;
  const Sample& last = samples.back();
  ASSERT_GT(last.ns - from->ns, 500'000'000LL) << trace;
  const double rate = (last.pos - from->pos) / ((last.ns - from->ns) / 1e6);
  EXPECT_GT(rate, 0.9) << "slower than real time after the hold: " << trace;
  EXPECT_LT(rate, 1.1);
  VideoRegistry::Instance().Release(live->id());
}

// ---- iOS: frames dropped and the A/V offset of a display with its own timebase ----

TEST(LateFrameCounter, FramesInTimeAreShownLateOnesOffsetAndTooLateOnesDropped) {
  LateFrameCounter c;
  VideoRenderStats st;
  const int64_t ns = 1'000'000'000;
  // No clock yet (a seek, paused): nothing is late.
  EXPECT_TRUE(c.OnFrame(0, kFrameUs, ns, &st));
  // A clock that stands still (a keyframe seek to 2.5 s shows the keyframe at
  // 2 s; buffering): nothing is late.
  c.OnClock(2'500'000, ns - 2'000'000);
  c.OnClock(2'500'000, ns - 1'000'000);
  EXPECT_TRUE(c.OnFrame(2'000'000, kFrameUs, ns, &st));
  EXPECT_EQ(st.dropped, 0);
  EXPECT_EQ(st.avOffsetMsMean, 0.0);
  c.OnClock(995'000, ns - 1'000'000);
  c.OnClock(1'000'000, ns);
  // Ahead of the clock: shown when due, no offset.
  EXPECT_TRUE(c.OnFrame(1'100'000, kFrameUs, ns + 1'000'000, &st));
  EXPECT_EQ(st.avOffsetMsMean, 0.0);
  // 20 ms late: shown at once, 20 ms behind.
  EXPECT_TRUE(c.OnFrame(980'000, kFrameUs, ns + 1'000'000, &st));
  EXPECT_NEAR(st.avOffsetMsMean, -2.0, 1e-9);
  // More than a frame late: a newer frame is due, this one is not shown.
  EXPECT_FALSE(c.OnFrame(900'000, kFrameUs, ns + 1'000'000, &st));
  EXPECT_EQ(st.rendered, 4);
  EXPECT_EQ(st.dropped, 1);
  // A clock older than 50 ms (the player stopped draining): not late.
  EXPECT_TRUE(c.OnFrame(0, kFrameUs, ns + 60'000'000, &st));
  c.OnClock(2'000'000, ns + 69'000'000);
  c.OnClock(2'001'000, ns + 70'000'000);
  c.Reset();
  EXPECT_TRUE(c.OnFrame(0, kFrameUs, ns + 71'000'000, &st));
  EXPECT_EQ(st.dropped, 1);
  VideoTrackInfo t;
  EXPECT_EQ(LateFrameCounter::FrameUs(t), 33'333);
  t.nominalFps = {25, 1};
  EXPECT_EQ(LateFrameCounter::FrameUs(t), 40'000);
}

TEST(PreviewAudioFailure, ATrackTheDecoderCannotOpenSaysDecodeFailed) {
  // A live buffer whose producer gave an AAC config the decoder refuses.
  auto ev = Listen();
  auto live = EmptyLive();
  GiveConfig(live.get());
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.codecName = "aac";
  a.decodable = true;
  a.sampleRate = 48000;
  a.channels = 2;
  a.extradata = {0xff, 0xff, 0xff, 0xff};  // no valid AudioSpecificConfig
  ASSERT_TRUE(live->SetAudioConfig(a).ok);
  AppendFrames(live.get(), 0, 30);
  PreviewPlayerOptions opts = LiveNoSound();
  opts.audioDecision = AudioDecision::Track;
  auto p = Prepared(live, opts, "vprev_decode_failed", false);
  p->TakeAudioRenderer(std::make_unique<TestOut>());
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, 0).status.ok);
  Pump(p.get(), 3);
  ASSERT_EQ(ev->Count("audioUnavailable"), 1);
  const std::string e = ev->Last("audioUnavailable");
  EXPECT_EQ(Field(e, "reason"), "\"decodeFailed\"") << e;
  EXPECT_EQ(Field(e, "code"), "\"VIDEO_AUDIO_DECODE_FAILED\"") << e;
  const std::string audio = AudioOf(p->SnapshotJson());
  EXPECT_NE(audio.find("\"reason\":\"decodeFailed\""), std::string::npos) << audio;
  EXPECT_NE(p->state().state, PreviewState::Error);
  Done(p);
}
