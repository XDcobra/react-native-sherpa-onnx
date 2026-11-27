// A following preview holds at the live edge (buffering) instead of running
// past it, the ring overtaking the playhead jumps it to the oldest frame
// (positionEvicted), and seek results say clamped / superseded with the real
// request, settled when the seek ends.
#include "VideoRegistry.h"
#include "live/LiveVideoEntry.h"
#include "preview/PlaybackController.h"
#include "preview/PreviewPlayer.h"
#include "preview/PreviewTime.h"
#include "preview/Renderers.h"
#include "synth.h"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

constexpr int64_t kFrameUs = 33333;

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
  std::string Dump() {
    std::lock_guard<std::mutex> l(mu);
    std::string o;
    for (const auto& e : all) o += e.first + " " + e.second + "\n";
    return o;
  }
  bool HasState(const std::string& state) {
    std::lock_guard<std::mutex> l(mu);
    for (const auto& e : all) {
      if (e.first == "stateChanged" &&
          e.second.find("\"state\":\"" + state + "\"") != std::string::npos) {
        return true;
      }
    }
    return false;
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

/** The text of the number after `"key":` in a JSON object ("" when absent). */
std::string JsonText(const std::string& json, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  const auto pos = json.find(k);
  if (pos == std::string::npos) return {};
  auto end = json.find_first_of(",}", pos + k.size());
  return json.substr(pos + k.size(), end - pos - k.size());
}

double JsonNumber(const std::string& json, const std::string& key) {
  const std::string t = JsonText(json, key);
  return t.empty() ? -1e18 : std::atof(t.c_str());
}

std::shared_ptr<VideoEntry> Clip(int frames) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), frames, 15, false);
  return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
}

std::shared_ptr<LiveVideoEntry> LiveBuffer(int64_t ringSeconds = 10) {
  LiveVideoOptions opts;
  opts.ringSeconds = ringSeconds;
  opts.spool.mode = SpoolRetentionMode::None;
  auto e = LiveVideoEntry::Create(opts, "/tmp");
  VideoTrackInfo t = test::DefaultTrack();
  EXPECT_TRUE(e->SetCodecConfig(VideoCodec::H264, {}, t).ok);
  return e;
}

/** Appends frames [from, to) at 30 fps, a keyframe every 30. */
void AppendFrames(LiveVideoEntry* e, int from, int to) {
  for (int i = from; i < to; ++i) {
    const int64_t pts = static_cast<int64_t>(i) * kFrameUs;
    auto p = FakeDecoderBackend::MakePacket(i, pts, pts, i % 30 == 0 ? kSampleKey : 0);
    ASSERT_TRUE(e->AppendPacket(p).ok);
  }
}

/**
 * A clock the test moves while it runs; a rate change anchors it where the
 * player says, and a stopped clock stays there.
 */
class TestClock : public IPlaybackClock {
 public:
  explicit TestClock(int64_t* now) : now_(now) {}
  int64_t NowMediaUs() override { return rate_ > 0 ? *now_ : anchor_; }
  void SetRate(double rate, int64_t atMediaUs) override {
    rate_ = rate;
    anchor_ = atMediaUs;
    *now_ = atMediaUs;
  }
  bool audioMastered() const override { return false; }

 private:
  int64_t* now_;
  double rate_ = 0;
  int64_t anchor_ = 0;
};

/**
 * A renderer that shows the first displayable packet of each run at once
 * (unless held) and reports the end of stream; it takes packets while `ready`.
 */
class ShowingVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    ++submitted;
    lastPtsUs = pkt.ptsUs;
    if (display && gen != shownGen) {
      if (hold) {
        if (heldGen != gen) {
          heldGen = gen;
          heldPts = pkt.ptsUs;
        }
        return Status::Ok();
      }
      shownGen = gen;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return ready; }
  void Flush(uint64_t) override { heldGen = 0; }
  void SignalEos(uint64_t gen) override {
    ++eos;
    if (onEos) onEos(gen);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  /** Shows the frame a held run stopped at. */
  void Release() {
    hold = false;
    if (heldGen != 0 && onFirstFrameShown) {
      shownGen = heldGen;
      onFirstFrameShown(heldGen, heldPts);
    }
    heldGen = 0;
  }
  bool ready = true;
  bool hold = false;
  int submitted = 0;
  int eos = 0;
  int64_t lastPtsUs = -1;
  uint64_t shownGen = 0;
  uint64_t heldGen = 0;
  int64_t heldPts = 0;
};

/**
 * Create as the bridges do (options, Prepare, Prepared), without the pump
 * thread: the test pumps. `video` (if any) is the view's renderer; the view
 * attaches.
 */
std::shared_ptr<PreviewPlayer> Create(std::shared_ptr<VideoEntry> entry,
                                      PreviewPlayerOptions opts, const char* id,
                                      std::unique_ptr<ShowingVideo> video,
                                      int64_t* clockNow) {
  auto p = std::make_shared<PreviewPlayer>(id, std::move(entry), std::move(opts));
  p->StopPump();
  if (clockNow) p->SetClock(std::make_unique<TestClock>(clockNow));
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  if (video) p->TakeVideoRenderer(std::move(video));
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  EXPECT_TRUE(p->Post(in, p->state().positionUs).status.ok);
  return p;
}

PreviewPlayerOptions LiveOpts(bool atEdge, int64_t targetUs = 500'000,
                              int64_t maxUs = 3'000'000) {
  PreviewPlayerOptions o;
  o.audioDecision = AudioDecision::Absent;
  o.controller.isLive = true;
  o.controller.liveStartAtEdge = atEdge;
  o.controller.liveTargetLatencyUs = targetUs;
  o.controller.liveMaxLatencyUs = maxUs;
  return o;
}

void Pump(PreviewPlayer* p, int n = 1) {
  for (int i = 0; i < n; ++i) p->PumpOnce();
}

/** Waits past the player's live check interval (100 ms) and pumps once. */
void PumpAfterLiveCheck(PreviewPlayer* p) {
  std::this_thread::sleep_for(std::chrono::milliseconds(110));
  p->PumpOnce();
}

void Done(PreviewPlayer* p) {
  p->Post({PreviewInputKind::Release}, 0);
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

}  // namespace

// ---- the clock holds at the live edge ----

TEST(PreviewLiveHold, AFollowingPlayerBuffersAtTheEdgeInsteadOfRunningPast) {
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 30);
  const int64_t edge = live->Info().liveEdgeUs;
  int64_t now = 0;
  auto p = Create(live, LiveOpts(true), "vprev_hold", std::make_unique<ShowingVideo>(),
                  &now);
  Pump(p.get(), 3);
  ASSERT_EQ(p->state().state, PreviewState::Paused);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  // The clock passes the newest frame the producer delivered.
  now = edge + 300'000;
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Buffering);
  EXPECT_TRUE(ev->HasState("buffering"));
  EXPECT_LE(p->state().positionUs, edge + kFrameUs) << "held at the edge";
  const std::string snap = p->SnapshotJson();
  EXPECT_NE(snap.find("\"state\":\"buffering\""), std::string::npos) << snap;
  EXPECT_LE(JsonNumber(snap, "positionMs"), (edge + kFrameUs) / 1000.0) << snap;
  // A second of new frames: it plays on from where it held.
  AppendFrames(live.get(), 30, 60);
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Playing);
  EXPECT_LE(p->state().positionUs, edge + kFrameUs);
  EXPECT_EQ(ev->Count("liveEdgeResync"), 0);
  Done(p.get());
}

TEST(PreviewLiveHold, AnEmptyRecordingBufferBuffersUntilFramesArrive) {
  auto ev = Listen();
  auto live = LiveBuffer();
  int64_t now = 0;
  // No view: the clock and the sound run on their own.
  auto p = Create(live, LiveOpts(true), "vprev_hold_empty", nullptr, &now);
  ASSERT_EQ(p->state().state, PreviewState::Paused);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  ASSERT_EQ(p->state().state, PreviewState::Playing);
  now = 400'000;
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Buffering);
  EXPECT_EQ(p->state().positionUs, 0);
  AppendFrames(live.get(), 0, 30);
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Playing);
  Done(p.get());
}

TEST(PreviewLiveHold, AViewWaitingForTheFirstFrameDoesNotRunTheClock) {
  auto ev = Listen();
  auto live = LiveBuffer();
  int64_t now = 0;
  auto p = Create(live, LiveOpts(true), "vprev_hold_empty_view",
                  std::make_unique<ShowingVideo>(), &now);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  now = 400'000;
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Seeking) << "waits for a frame";
  EXPECT_EQ(p->state().positionUs, 0);
  AppendFrames(live.get(), 0, 30);
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Playing);
  EXPECT_LE(p->state().positionUs, live->Info().liveEdgeUs);
  Done(p.get());
}

TEST(PreviewLiveHold, AFinishWhileBufferingEndsPlayback) {
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 30);
  const int64_t edge = live->Info().liveEdgeUs;
  int64_t now = 0;
  auto p = Create(live, LiveOpts(true), "vprev_hold_finish",
                  std::make_unique<ShowingVideo>(), &now);
  Pump(p.get(), 3);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  now = edge + 200'000;
  Pump(p.get(), 2);
  ASSERT_EQ(p->state().state, PreviewState::Buffering);
  ASSERT_TRUE(live->Finish().ok);
  for (int i = 0; i < 4 && ev->Count("ended") == 0; ++i) PumpAfterLiveCheck(p.get());
  EXPECT_EQ(ev->Count("ended"), 1);
  EXPECT_EQ(p->state().state, PreviewState::Ended);
  Done(p.get());
}

TEST(PreviewLiveHold, APauseWhileBufferingStaysPausedWhenFramesArrive) {
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 30);
  const int64_t edge = live->Info().liveEdgeUs;
  int64_t now = 0;
  auto p = Create(live, LiveOpts(true), "vprev_hold_pause",
                  std::make_unique<ShowingVideo>(), &now);
  Pump(p.get(), 3);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  now = edge + 200'000;
  Pump(p.get(), 2);
  ASSERT_EQ(p->state().state, PreviewState::Buffering);
  ASSERT_TRUE(p->Post({PreviewInputKind::Pause}, p->state().positionUs).status.ok);
  AppendFrames(live.get(), 30, 90);
  Pump(p.get(), 3);
  EXPECT_EQ(p->state().state, PreviewState::Paused);
  Done(p.get());
}

// ---- the ring overtakes the playhead ----

TEST(PreviewLiveEvict, TheSeekableRangeOfARingWithoutSpoolIsTheRing) {
  auto live = LiveBuffer(1);
  AppendFrames(live.get(), 0, 120);
  const VideoBufferInfo info = live->Info();
  ASSERT_GT(info.ringEvictedFrames, 0);
  EXPECT_EQ(info.seekableRange.startUs, info.ringRange.startUs)
      << "evicted frames are not seekable";
  EXPECT_GT(info.seekableRange.startUs, 0);
}

TEST(PreviewLiveEvict, APausedPlayerOvertakenByTheRingJumpsToTheOldestFrame) {
  auto ev = Listen();
  auto live = LiveBuffer(1);
  AppendFrames(live.get(), 0, 30);
  int64_t now = 0;
  auto p = Create(live, LiveOpts(false), "vprev_evict_paused",
                  std::make_unique<ShowingVideo>(), &now);
  Pump(p.get(), 3);
  ASSERT_EQ(p->state().state, PreviewState::Paused);
  ASSERT_EQ(p->state().positionUs, 0);
  AppendFrames(live.get(), 30, 120);
  const int64_t oldest = live->Info().ringRange.startUs;
  ASSERT_GT(oldest, 0);
  Pump(p.get(), 4);
  ASSERT_EQ(ev->Count("positionEvicted"), 1) << ev->Dump();
  const std::string j = ev->Last("positionEvicted");
  EXPECT_EQ(JsonNumber(j, "previousMs"), 0) << j;
  EXPECT_EQ(JsonNumber(j, "newMs"), oldest / 1000.0) << j;
  EXPECT_EQ(p->state().state, PreviewState::Paused) << "the play state is kept";
  EXPECT_GE(p->state().positionUs, oldest);
  Done(p.get());
}

TEST(PreviewLiveEvict, AFeederThatReachesEvictedFramesJumpsInsteadOfEnding) {
  auto ev = Listen();
  auto live = LiveBuffer(1);
  AppendFrames(live.get(), 0, 30);
  int64_t now = 0;
  auto video = std::make_unique<ShowingVideo>();
  ShowingVideo* v = video.get();
  auto p = Create(live, LiveOpts(false), "vprev_evict_feed", std::move(video), &now);
  Pump(p.get(), 3);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  // A decoder that stopped taking packets while the ring moved on.
  v->ready = false;
  AppendFrames(live.get(), 30, 150);
  now = 100'000;
  v->ready = true;
  Pump(p.get(), 6);
  EXPECT_EQ(ev->Count("ended"), 0) << "evicted frames are not the end";
  EXPECT_EQ(v->eos, 0);
  EXPECT_GE(ev->Count("positionEvicted"), 1);
  EXPECT_NE(p->state().state, PreviewState::Ended);
  Done(p.get());
}

// ---- seek results ----

TEST(PreviewSeekOutcomeKinds, AClampedSeekSaysClamped) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = Create(entry, opts, "vprev_clamped", nullptr, nullptr);
  std::optional<PreviewSeekOutcome> before;
  ASSERT_TRUE(p->SeekTo(-500'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { before = o; })
                  .status.ok);
  ASSERT_TRUE(before.has_value());
  EXPECT_STREQ(before->result, "clamped");
  EXPECT_EQ(before->requestedUs, -500'000);
  EXPECT_EQ(before->actualUs, 0);
  std::optional<PreviewSeekOutcome> after;
  ASSERT_TRUE(p->SeekTo(9'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { after = o; })
                  .status.ok);
  ASSERT_TRUE(after.has_value());
  EXPECT_STREQ(after->result, "clamped");
  EXPECT_EQ(after->requestedUs, 9'000'000);
  std::optional<PreviewSeekOutcome> inside;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { inside = o; })
                  .status.ok);
  ASSERT_TRUE(inside.has_value());
  EXPECT_STREQ(inside->result, "completed");
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, ARapidDoubleSeekSupersedesTheFirst) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto video = std::make_unique<ShowingVideo>();
  ShowingVideo* v = video.get();
  auto p = Create(entry, opts, "vprev_superseded", std::move(video), nullptr);
  Pump(p.get(), 3);
  ASSERT_EQ(p->state().state, PreviewState::Paused);
  v->hold = true;
  std::vector<PreviewSeekOutcome> first, second;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { first.push_back(o); })
                  .status.ok);
  Pump(p.get(), 2);
  EXPECT_TRUE(first.empty()) << "a seek settles when its frame is shown";
  ASSERT_TRUE(p->SeekTo(2'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { second.push_back(o); })
                  .status.ok);
  ASSERT_EQ(first.size(), 1u);
  EXPECT_STREQ(first[0].result, "superseded");
  EXPECT_EQ(first[0].requestedUs, 1'000'000);
  EXPECT_TRUE(second.empty());
  Pump(p.get(), 3);
  v->Release();
  ASSERT_EQ(second.size(), 1u);
  EXPECT_STREQ(second[0].result, "completed");
  EXPECT_EQ(second[0].requestedUs, 2'000'000);
  EXPECT_NEAR(second[0].actualUs, 2'000'000, kFrameUs);
  EXPECT_EQ(first.size(), 1u) << "settled once";
  Done(p.get());
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, SeekCompletedCarriesTheRequestAndTheMode) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = Create(entry, opts, "vprev_seekcompleted", std::make_unique<ShowingVideo>(),
                  nullptr);
  Pump(p.get(), 3);
  // Between two frames: the nearest one is shown.
  ASSERT_TRUE(p->SeekTo(1'010'000, SeekMode::Accurate).status.ok);
  Pump(p.get(), 3);
  std::string j = ev->Last("seekCompleted");
  ASSERT_FALSE(j.empty());
  EXPECT_EQ(JsonNumber(j, "requestedMs"), 1010) << j;
  EXPECT_EQ(JsonText(j, "status"), "\"completed\"") << j;
  ASSERT_TRUE(p->SeekTo(2'000'000, SeekMode::Keyframe).status.ok);
  Pump(p.get(), 3);
  j = ev->Last("seekCompleted");
  EXPECT_NE(j.find("\"mode\":\"keyframe\""), std::string::npos) << j;
  Done(p.get());
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, TimesKeepTheirMicroseconds) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = Create(entry, opts, "vprev_us", std::make_unique<ShowingVideo>(), nullptr);
  Pump(p.get(), 3);
  ASSERT_TRUE(p->SeekTo(46 * kFrameUs, SeekMode::Accurate).status.ok);
  Pump(p.get(), 3);
  // Frame 46 at 30 fps: 1533.318 ms.
  const std::string j = ev->Last("seekCompleted");
  EXPECT_EQ(JsonText(j, "actualMs"), "1533.318") << j;
  EXPECT_EQ(JsonText(j, "requestedMs"), "1533.318") << j;
  EXPECT_EQ(JsonText(p->SnapshotJson(), "positionMs"), "1533.318");
  Done(p.get());
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, AReleaseRejectsThePendingSeek) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto video = std::make_unique<ShowingVideo>();
  video->hold = true;
  auto p = Create(entry, opts, "vprev_release_pending", std::move(video), nullptr);
  std::vector<PreviewSeekOutcome> got;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { got.push_back(o); })
                  .status.ok);
  p->Post({PreviewInputKind::Release}, 0);
  ASSERT_EQ(got.size(), 1u);
  EXPECT_FALSE(got[0].status.ok);
  EXPECT_EQ(got[0].status.errorCode, kErrPreviewReleased);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, AViewThatDetachesMidSeekStillSettlesIt) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto video = std::make_unique<ShowingVideo>();
  video->hold = true;
  auto p = Create(entry, opts, "vprev_detach_pending", std::move(video), nullptr);
  std::vector<PreviewSeekOutcome> got;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { got.push_back(o); })
                  .status.ok);
  p->DetachVideoRenderer();
  ASSERT_EQ(got.size(), 1u);
  EXPECT_TRUE(got[0].status.ok);
  EXPECT_EQ(got[0].requestedUs, 1'000'000);
  EXPECT_NE(p->state().state, PreviewState::Seeking);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekOutcomeKinds, AViewAttachingMidSeekCarriesTheSeekOver) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto video = std::make_unique<ShowingVideo>();
  ShowingVideo* v = video.get();
  v->hold = true;
  auto p = Create(entry, opts, "vprev_attach_pending", std::move(video), nullptr);
  std::vector<PreviewSeekOutcome> got;
  ASSERT_TRUE(p->SeekTo(-300'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { got.push_back(o); })
                  .status.ok);
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, p->state().positionUs).status.ok);
  EXPECT_TRUE(got.empty()) << "a view restart is not a newer seek";
  Pump(p.get(), 3);
  v->Release();
  ASSERT_EQ(got.size(), 1u);
  EXPECT_STREQ(got[0].result, "clamped");
  EXPECT_EQ(got[0].requestedUs, -300'000);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

// ---- controller rules the hold makes reachable ----

TEST(PreviewControllerResume, AViewAttachingToAPausedPreviewDoesNotStartIt) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.videoAttached = true;
  s.seekableEndUs = 3'000'000;
  // A seek while playing, then a pause.
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 1'000'000;
  auto r = PlaybackController::Handle(s, seek, 500'000);
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = r.state.gen;
  shown.shownPtsUs = 1'000'000;
  r = PlaybackController::Handle(r.state, shown, 1'000'000);
  ASSERT_EQ(r.state.state, PreviewState::Playing);
  r = PlaybackController::Handle(r.state, {PreviewInputKind::Pause}, 1'200'000);
  ASSERT_EQ(r.state.state, PreviewState::Paused);
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  r = PlaybackController::Handle(r.state, attach, 1'200'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_FALSE(r.state.resumeAfter) << "a paused preview stays paused";
}

TEST(PreviewControllerResume, StepFrameWhileBufferingIsLegal) {
  ControllerState s;
  s.state = PreviewState::Buffering;
  s.resumeAfter = true;
  s.seekableEndUs = 3'000'000;
  PreviewInput step;
  step.kind = PreviewInputKind::StepFrame;
  step.hasTarget = true;
  step.tUs = 1'033'333;
  auto r = PlaybackController::Handle(s, step, 1'000'000);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_FALSE(r.state.resumeAfter);
}

// ---- one millisecond representation on both platforms ----

TEST(PreviewTime, MillisecondsKeepTheMicroseconds) {
  EXPECT_EQ(MsJson(1'533'318), "1533.318");
  EXPECT_EQ(MsJson(1'500'000), "1500");
  EXPECT_EQ(MsJson(1'500'500), "1500.5");
  EXPECT_EQ(MsJson(1), "0.001");
  EXPECT_EQ(MsJson(0), "0");
  EXPECT_EQ(MsJson(-1'200'000), "-1200");
  EXPECT_EQ(MsJson(-500), "-0.5");
  EXPECT_EQ(MsJson(-1'533'333), "-1533.333");
  EXPECT_DOUBLE_EQ(MsValue(1'533'333), 1533.333);
  EXPECT_DOUBLE_EQ(std::atof(MsJson(1'533'333).c_str()), MsValue(1'533'333))
      << "the JSON number and the bridge number are the same double";
}

TEST(PreviewTime, AFractionalRequestIsRoundedOnce) {
  EXPECT_EQ(UsFromMs(1533.333), 1'533'333);
  EXPECT_EQ(UsFromMs(1533.3334), 1'533'333);
  EXPECT_EQ(UsFromMs(0.0005), 1);
  EXPECT_EQ(UsFromMs(-300), -300'000);
  // 1000.001 * 1000 is just under 1000001 in doubles: truncating loses a µs.
  EXPECT_EQ(UsFromMs(1000.001), 1'000'001);
}

TEST(PreviewAudioInterrupted, ThePreviewPausesAndTheSnapshotSaysInterrupted) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto p = Create(entry, opts, "vprev_interrupted", nullptr, nullptr);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  p->AudioInterrupted("sessionInterruption");
  EXPECT_EQ(p->state().state, PreviewState::Paused);
  EXPECT_EQ(ev->Count("audioInterrupted"), 1);
  EXPECT_NE(ev->Last("audioInterrupted").find("sessionInterruption"), std::string::npos);
  EXPECT_NE(p->SnapshotJson().find("\"status\":\"interrupted\""), std::string::npos)
      << p->SnapshotJson();
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  EXPECT_EQ(p->SnapshotJson().find("\"status\":\"interrupted\""), std::string::npos);
  Done(p.get());
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewAudioUnavailable, TheEventSaysTheDocumentedReasonAndCode) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto p = Create(entry, opts, "vprev_audiofail", nullptr, nullptr);
  PreviewInput failed;
  failed.kind = PreviewInputKind::AudioFailed;
  failed.status = Status::Fail(kErrPreviewAudioOutputFailed, "AudioTrack \"write\"");
  ASSERT_TRUE(p->Post(failed, p->state().positionUs).status.ok);
  const std::string j = ev->Last("audioUnavailable");
  EXPECT_NE(j.find("\"reason\":\"outputFailed\""), std::string::npos) << j;
  EXPECT_NE(j.find("\"code\":\"VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED\""), std::string::npos)
      << j;
  EXPECT_NE(j.find("\\\"write\\\""), std::string::npos) << "escaped: " << j;
  Done(p.get());
  VideoRegistry::Instance().Release(entry->id());
}

namespace {

/** A renderer that cannot take this stream (no codec config when it was made). */
class RefusingVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override {
    return Status::Fail(kErrDecoderUnavailable, "no format");
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
};

}  // namespace

TEST(PreviewSeekOutcomeKinds, ASeekARendererRefusesStillSettles) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = std::make_shared<PreviewPlayer>("vprev_refused", entry, opts);
  p->StopPump();
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  p->TakeVideoRenderer(std::make_unique<RefusingVideo>());
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, 0).status.ok);
  std::vector<PreviewSeekOutcome> got;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { got.push_back(o); })
                  .status.ok);
  Pump(p.get(), 2);
  ASSERT_EQ(got.size(), 1u) << "the promise does not wait for good";
  EXPECT_TRUE(got[0].status.ok);
  EXPECT_EQ(got[0].requestedUs, 1'000'000);
  EXPECT_NE(p->state().state, PreviewState::Seeking);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

namespace {

/** A renderer that takes every packet and never shows a frame (its decoder loses them all). */
class SilentVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override { return Status::Ok(); }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
};

}  // namespace

// The decoder lost every frame after the seek (or the frame it lands on was the last one and
// was lost): the renderer never reports a first frame. The feed reached the end of the stream,
// and the seek settles where it was going instead of waiting for good.
TEST(PreviewSeekOutcomeKinds, ASeekThatShowsNoFrameSettlesAfterTheFeedEnded) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = std::make_shared<PreviewPlayer>("vprev_silent", entry, opts);
  p->StopPump();
  int64_t nowNs = 1'000'000'000;
  p->SetTimeSource([&nowNs] { return nowNs; });
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  p->TakeVideoRenderer(std::make_unique<SilentVideo>());
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, 0).status.ok);
  std::vector<PreviewSeekOutcome> got;
  ASSERT_TRUE(p->SeekTo(1'000'000, SeekMode::Accurate,
                        [&](const PreviewSeekOutcome& o) { got.push_back(o); })
                  .status.ok);
  for (int i = 0; i < 30; ++i) {
    Pump(p.get(), 1);
    nowNs += 100'000'000;  // the whole feed and 2 s more
  }
  ASSERT_EQ(got.size(), 1u) << "the promise does not wait for good";
  EXPECT_TRUE(got[0].status.ok);
  EXPECT_NE(p->state().state, PreviewState::Seeking);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewLiveHold, AClockThatStopsAtTheNewestFrameBuffersToo) {
  // A clock that follows the sound stops where the sound ends: at the newest
  // frame's time, a frame short of the edge (where that frame ends).
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 30);
  const int64_t newest = 29 * kFrameUs;
  ASSERT_GT(live->Info().liveEdgeUs, newest);
  int64_t now = 0;
  auto p = Create(live, LiveOpts(true), "vprev_hold_pts", std::make_unique<ShowingVideo>(),
                  &now);
  Pump(p.get(), 3);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  now = newest;
  Pump(p.get(), 2);
  EXPECT_EQ(p->state().state, PreviewState::Buffering);
  EXPECT_EQ(p->state().positionUs, newest);
  Done(p.get());
}
