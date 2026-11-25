// The create options reach the player (start position, live start and
// latencies, volume), the live edge resync is emitted, a live buffer's tail is
// not its end, and the seek results carry the target.
#include "VideoPacketReader.h"
#include "VideoRegistry.h"
#include "audio/AudioPacketReader.h"
#include "live/LiveVideoEntry.h"
#include "preview/PlaybackController.h"
#include "preview/PreviewOptions.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "preview/VideoFeeder.h"
#include "synth.h"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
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

/** The number after `"key":` in a flat JSON object (-1 when absent). */
long long JsonNumber(const std::string& json, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  const auto pos = json.find(k);
  if (pos == std::string::npos) return -1;
  return std::atoll(json.c_str() + pos + k.size());
}

std::shared_ptr<VideoEntry> Clip(int frames) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), frames, 15, false);
  return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
}

std::shared_ptr<LiveVideoEntry> LiveBuffer() {
  LiveVideoOptions opts;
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

/** A clock the test moves; a rate change anchors it where the player says. */
class TestClock : public IPlaybackClock {
 public:
  explicit TestClock(int64_t* now) : now_(now) {}
  int64_t NowMediaUs() override { return *now_; }
  void SetRate(double, int64_t atMediaUs) override { *now_ = atMediaUs; }
  bool audioMastered() const override { return false; }

 private:
  int64_t* now_;
};

class EosCountingVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override {
    ++submitted;
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override { ++eos; }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  int submitted = 0;
  int eos = 0;
};

/** Create as the bridges do: options, Prepare, Prepared, then the view attaches. */
std::shared_ptr<PreviewPlayer> Create(std::shared_ptr<VideoEntry> entry,
                                      PreviewPlayerOptions opts,
                                      const char* id) {
  auto p = std::make_shared<PreviewPlayer>(id, std::move(entry), std::move(opts));
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  return p;
}

void Attach(PreviewPlayer* p) {
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(in, p->state().positionUs).status.ok);
}

VideoBufferInfo OfflineInfo() {
  VideoBufferInfo info;
  info.kind = VideoKind::Offline;
  return info;
}

}  // namespace

// ---- create options (one reader for Android and iOS) ----

TEST(PreviewOptions, TheCreateOptionsJsSendsAreRead) {
  const std::string json =
      "{\"audio\":{\"source\":\"track\",\"required\":false},\"startAtMs\":1500,"
      "\"live\":{\"startAt\":\"oldest\",\"targetLatencyMs\":500,\"maxLatencyMs\":1500},"
      "\"volume\":0.25,\"muted\":true,\"loop\":true,\"pauseOnBackground\":false,"
      "\"progressIntervalMs\":100,\"decodePolicy\":\"software\"}";
  const auto o = ParsePreviewCreateOptions(json, OfflineInfo());
  EXPECT_EQ(o.controller.startAtUs, 1'500'000);
  EXPECT_FALSE(o.controller.liveStartAtEdge);
  EXPECT_EQ(o.controller.liveTargetLatencyUs, 500'000);
  EXPECT_EQ(o.controller.liveMaxLatencyUs, 1'500'000);
  EXPECT_FLOAT_EQ(o.volume, 0.25f);
  EXPECT_TRUE(o.muted);
  EXPECT_TRUE(o.controller.loop);
  EXPECT_FALSE(o.controller.pauseOnBackground);
  EXPECT_EQ(o.progressIntervalMs, 100);
  ASSERT_TRUE(o.decodePolicy.has_value());
  EXPECT_EQ(*o.decodePolicy, sherpa_onnx::codec::Policy::Software);
  EXPECT_EQ(o.audioDecision, AudioDecision::Absent);
}

TEST(PreviewOptions, AFractionalStartAndTheLiveEdgeStart) {
  const auto o = ParsePreviewCreateOptions(
      "{\"startAtMs\":1234.5,\"live\":{\"startAt\":\"liveEdge\"}}", OfflineInfo());
  EXPECT_EQ(o.controller.startAtUs, 1'234'500);
  EXPECT_TRUE(o.controller.liveStartAtEdge);
}

TEST(PreviewOptions, TheMaxLatencyDefaultStaysAboveTheTarget) {
  // A target over the old fixed 3 s default would land every resync past the
  // maximum and resync again at once.
  const auto o = ParsePreviewCreateOptions(
      "{\"live\":{\"targetLatencyMs\":5000}}", OfflineInfo());
  EXPECT_EQ(o.controller.liveTargetLatencyUs, 5'000'000);
  EXPECT_EQ(o.controller.liveMaxLatencyUs, 7'000'000);
  const auto d = ParsePreviewCreateOptions("{}", OfflineInfo());
  EXPECT_EQ(d.controller.liveTargetLatencyUs, 1'000'000);
  EXPECT_EQ(d.controller.liveMaxLatencyUs, 3'000'000);
}

TEST(PreviewOptions, DefaultsAndTheAudioChoice) {
  VideoBufferInfo info = OfflineInfo();
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.decodable = true;
  info.audio = a;
  const auto d = ParsePreviewCreateOptions("{}", info);
  EXPECT_EQ(d.controller.startAtUs, 0);
  EXPECT_TRUE(d.controller.liveStartAtEdge);
  EXPECT_FLOAT_EQ(d.volume, 1.f);
  EXPECT_FALSE(d.muted);
  EXPECT_FALSE(d.controller.loop);
  EXPECT_TRUE(d.controller.pauseOnBackground);
  EXPECT_EQ(d.progressIntervalMs, 250);
  EXPECT_FALSE(d.decodePolicy.has_value());
  EXPECT_EQ(d.audioDecision, AudioDecision::Track);
  const auto off = ParsePreviewCreateOptions(
      "{\"audio\":{\"source\":\"none\"}}", info);
  EXPECT_EQ(off.audioDecision, AudioDecision::Off);
  const auto req = ParsePreviewCreateOptions(
      "{\"audio\":{\"source\":\"track\",\"required\":true}}", info);
  EXPECT_TRUE(req.controller.audioRequired);
  const auto bad = ParsePreviewCreateOptions("{\"startAtMs\":", info);
  EXPECT_EQ(bad.controller.startAtUs, 0);
  EXPECT_FLOAT_EQ(bad.volume, 1.f);
}

// ---- where the preview starts ----

TEST(PreviewStart, AClipStartsAtStartAtUs) {
  auto ev = Listen();
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.startAtUs = 1'500'000;
  auto p = Create(entry, opts, "vprev_start_clip");
  EXPECT_EQ(p->state().positionUs, 1'500'000) << "create position";
  EXPECT_EQ(JsonNumber(p->SnapshotJson(), "positionMs"), 1500);
  Attach(p.get());
  EXPECT_EQ(p->state().positionUs, 1'500'000) << "first picture after the attach";
  EXPECT_EQ(JsonNumber(ev->Last("seekCompleted"), "actualMs"), 1500);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

TEST(PreviewStart, AStartPastTheEndIsTheEnd) {
  auto entry = Clip(60);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.startAtUs = 50'000'000;
  auto p = Create(entry, opts, "vprev_start_end");
  EXPECT_EQ(p->state().positionUs, entry->Info().seekableRange.endUs);
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewStart, ARecordingLiveBufferStartsAtTheEdgeMinusTheTarget) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 90);
  const int64_t edge = live->Info().liveEdgeUs;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.liveTargetLatencyUs = 500'000;
  opts.controller.startAtUs = 100'000;  // offline / finished only
  auto p = Create(live, opts, "vprev_start_edge");
  EXPECT_EQ(p->state().positionUs, edge - 500'000);
  EXPECT_TRUE(p->state().atLiveEdge);
  // The view attaching is not a seek away from the edge.
  Attach(p.get());
  EXPECT_TRUE(p->state().atLiveEdge);
  EXPECT_EQ(p->state().positionUs, edge - 500'000);
  p->Post({PreviewInputKind::Release}, 0);
}

TEST(PreviewStart, OldestStartsAtTheSeekableStartAndPlayDoesNotFollow) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = false;
  auto p = Create(live, opts, "vprev_start_oldest");
  EXPECT_EQ(p->state().positionUs, live->Info().seekableRange.startUs);
  EXPECT_FALSE(p->state().atLiveEdge);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
  // Following starts only at the edge (start or seekToLiveEdge); a play from the
  // oldest frame would be pulled to the edge by the next resync otherwise.
  EXPECT_FALSE(p->state().atLiveEdge);
  p->Post({PreviewInputKind::Release}, 0);
}

TEST(PreviewStart, AFinishedLiveBufferStartsAtStartAtUs) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 90);
  ASSERT_TRUE(live->Finish().ok);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.startAtUs = 1'000'000;
  auto p = Create(live, opts, "vprev_start_finished");
  EXPECT_EQ(p->state().positionUs, 1'000'000);
  EXPECT_FALSE(p->state().atLiveEdge);
  p->Post({PreviewInputKind::Release}, 0);
}

// ---- live edge resync ----

TEST(PreviewLiveResync, AFollowingPlayerThatFallsBehindJumpsToTheEdge) {
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 30);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.liveTargetLatencyUs = 500'000;
  opts.controller.liveMaxLatencyUs = 1'500'000;
  auto p = Create(live, opts, "vprev_resync");
  int64_t now = 0;
  p->SetClock(std::make_unique<TestClock>(&now));
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  ASSERT_EQ(p->state().state, PreviewState::Playing);
  // A burst from the producer: the edge is 4.4 s ahead of the playhead.
  now = 600'000;
  AppendFrames(live.get(), 30, 150);
  const int64_t edge = live->Info().liveEdgeUs;
  p->PumpOnce();
  ASSERT_EQ(ev->Count("liveEdgeResync"), 1);
  const std::string j = ev->Last("liveEdgeResync");
  EXPECT_EQ(JsonNumber(j, "lagMs"), (edge - 600'000) / 1000) << j;
  EXPECT_EQ(JsonNumber(j, "newMs"), (edge - 500'000) / 1000) << j;
  EXPECT_EQ(p->state().positionUs, edge - 500'000);
  EXPECT_EQ(p->state().state, PreviewState::Playing);
  EXPECT_TRUE(p->state().atLiveEdge);
  // Back near the edge: no second jump.
  p->PumpOnce();
  EXPECT_EQ(ev->Count("liveEdgeResync"), 1);
  p->StopPump();
  p->Post({PreviewInputKind::Release}, 0);
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

TEST(PreviewLiveResync, APlayerWatchingFromTheStartIsNotPulledToTheEdge) {
  auto ev = Listen();
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 150);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = false;
  opts.controller.liveTargetLatencyUs = 500'000;
  opts.controller.liveMaxLatencyUs = 1'500'000;
  auto p = Create(live, opts, "vprev_noresync");
  int64_t now = 0;
  p->SetClock(std::make_unique<TestClock>(&now));
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
  now = 100'000;
  p->PumpOnce();
  EXPECT_EQ(ev->Count("liveEdgeResync"), 0);
  EXPECT_EQ(p->state().positionUs, 100'000);
  p->StopPump();
  p->Post({PreviewInputKind::Release}, 0);
  PreviewRegistry::Instance().SetEventSink(nullptr);
}

// ---- the tail of a recording buffer is not its end ----

TEST(PreviewLiveTail, TheVideoReaderWaitsAtTheTailOfARecordingBuffer) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 10);
  VideoPacketReader reader(live);
  ASSERT_TRUE(reader.SeekToKeyframe(0).ok);
  for (int i = 0; i < 10; ++i) ASSERT_TRUE(reader.Next(0).ok());
  auto tail = reader.Next(0);
  EXPECT_FALSE(tail.ok());
  EXPECT_EQ(tail.status.errorCode, kErrTryAgain);
  EXPECT_FALSE(reader.eos());
  AppendFrames(live.get(), 10, 11);
  EXPECT_TRUE(reader.Next(0).ok()) << "the next packet after the wait";
  ASSERT_TRUE(live->Finish().ok);
  auto end = reader.Next(0);
  EXPECT_FALSE(end.ok());
  EXPECT_NE(end.status.errorCode, kErrTryAgain);
  EXPECT_TRUE(reader.eos());
}

TEST(PreviewLiveTail, TheVideoFeederDoesNotEndAtTheTailOfARecordingBuffer) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 10);
  EosCountingVideo video;
  VideoFeeder feeder(live, &video);
  feeder.Start(0, SeekMode::Accurate, 1);
  for (int i = 0; i < 5; ++i) feeder.Pump();
  EXPECT_EQ(video.submitted, 10);
  EXPECT_EQ(video.eos, 0) << "end of stream while the buffer still records";
  AppendFrames(live.get(), 10, 20);
  for (int i = 0; i < 5; ++i) feeder.Pump();
  EXPECT_EQ(video.submitted, 20);
  ASSERT_TRUE(live->Finish().ok);
  feeder.Pump();
  EXPECT_EQ(video.eos, 1);
}

TEST(PreviewLiveTail, TheAudioReaderWaitsAtTheTailOfARecordingBuffer) {
  auto live = LiveBuffer();
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.sampleRate = 48000;
  a.channels = 2;
  a.decodable = true;
  ASSERT_TRUE(live->SetAudioConfig(a).ok);
  AppendFrames(live.get(), 0, 1);
  for (int i = 0; i < 4; ++i) {
    EncodedPacket ap;
    ap.ptsUs = ap.dtsUs = static_cast<int64_t>(i) * 21333;
    ap.flags = kSampleKey;
    ap.payload.assign(16, static_cast<uint8_t>(i));
    ASSERT_TRUE(live->AppendAudioPacket(ap).ok);
  }
  AudioPacketReader reader(live);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(reader.Next(0).ok());
  auto tail = reader.Next(0);
  EXPECT_FALSE(tail.ok());
  EXPECT_EQ(tail.status.errorCode, kErrTryAgain);
  EXPECT_FALSE(reader.eos());
  ASSERT_TRUE(live->Finish().ok);
  auto end = reader.Next(0);
  EXPECT_FALSE(end.ok());
  EXPECT_NE(end.status.errorCode, kErrTryAgain);
}

// ---- seek results ----

TEST(PreviewSeekResult, SeekByReportsTheTargetItSeeksTo) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = Create(entry, opts, "vprev_seekby");
  Attach(p.get());
  auto a = p->SeekTo(500'000, SeekMode::Accurate);
  ASSERT_TRUE(a.status.ok);
  EXPECT_EQ(a.requestedUs, 500'000);
  EXPECT_EQ(a.actualUs, 500'000);
  auto b = p->SeekBy(300'000, SeekMode::Accurate);
  ASSERT_TRUE(b.status.ok);
  EXPECT_EQ(b.requestedUs, 800'000) << "requested is the target, not the delta";
  EXPECT_EQ(b.actualUs, 800'000);
  auto c = p->SeekBy(-2'000'000, SeekMode::Accurate);
  ASSERT_TRUE(c.status.ok);
  EXPECT_EQ(c.requestedUs, -1'200'000);
  EXPECT_EQ(c.actualUs, 0) << "clamped to the start";
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
}

TEST(PreviewSeekResult, StepAndLiveEdgeResults) {
  auto entry = Clip(90);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  auto p = Create(entry, opts, "vprev_step");
  Attach(p.get());
  ASSERT_TRUE(p->SeekTo(15 * kFrameUs, SeekMode::Accurate).status.ok);
  auto s = p->StepFrame(1);
  ASSERT_TRUE(s.status.ok);
  EXPECT_EQ(s.requestedUs, 16 * kFrameUs);
  EXPECT_EQ(s.actualUs, 16 * kFrameUs);
  auto back = p->StepFrame(-1);
  EXPECT_EQ(back.requestedUs, 15 * kFrameUs);
  EXPECT_EQ(back.actualUs, 15 * kFrameUs);
  auto edge = p->SeekToLiveEdge();
  EXPECT_FALSE(edge.status.ok) << "an offline clip has no live edge";
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());

  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 90);
  PreviewPlayerOptions lopts;
  lopts.audioDecision = AudioDecision::Absent;
  lopts.controller.isLive = true;
  lopts.controller.liveStartAtEdge = false;
  lopts.controller.liveTargetLatencyUs = 500'000;
  auto lp = Create(live, lopts, "vprev_step_live");
  Attach(lp.get());
  auto l = lp->SeekToLiveEdge();
  ASSERT_TRUE(l.status.ok);
  EXPECT_EQ(l.requestedUs, live->Info().liveEdgeUs);
  EXPECT_EQ(l.actualUs, live->Info().liveEdgeUs - 500'000);
  EXPECT_TRUE(lp->state().atLiveEdge);
  lp->Post({PreviewInputKind::Release}, 0);
}

// ---- the controller's live rules ----

namespace {

ControllerState Following() {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.isLive = true;
  s.isRecording = true;
  s.atLiveEdge = true;
  s.liveTargetLatencyUs = 1'000'000;
  s.liveMaxLatencyUs = 3'000'000;
  s.liveEdgeUs = 5'000'000;
  s.seekableEndUs = 5'000'000;
  s.positionUs = 4'000'000;
  return s;
}

PreviewInput LiveUpdate(int64_t edgeUs, int64_t startUs = 0) {
  PreviewInput in;
  in.kind = PreviewInputKind::LiveUpdate;
  in.tUs = edgeUs;
  in.range.startUs = startUs;
  in.range.endUs = edgeUs;
  return in;
}

const PreviewEffect* Find(const HandleResult& r, PreviewEffectKind k) {
  for (const auto& e : r.effects) {
    if (e.kind == k) return &e;
  }
  return nullptr;
}

}  // namespace

TEST(PreviewLiveRules, LagOverTheMaximumSeeksToTheEdgeMinusTheTarget) {
  auto r = PlaybackController::Handle(Following(), LiveUpdate(9'000'000), 5'500'000);
  ASSERT_TRUE(r.status.ok);
  const PreviewEffect* ev = Find(r, PreviewEffectKind::EmitLiveEdgeResync);
  ASSERT_NE(ev, nullptr);
  EXPECT_EQ(ev->tUs, 3'500'000);
  EXPECT_EQ(ev->actualUs, 8'000'000);
  const PreviewEffect* feed = Find(r, PreviewEffectKind::StartFeed);
  ASSERT_NE(feed, nullptr);
  EXPECT_EQ(feed->tUs, 8'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.resumeAfter);
  EXPECT_TRUE(r.state.atLiveEdge);
  EXPECT_EQ(r.state.liveEdgeUs, 9'000'000);
  EXPECT_EQ(r.state.seekableEndUs, 9'000'000);
}

TEST(PreviewLiveRules, LagWithinTheMaximumOnlyMovesTheEdge) {
  auto r = PlaybackController::Handle(Following(), LiveUpdate(8'000'000, 1'000'000),
                                      5'500'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(Find(r, PreviewEffectKind::EmitLiveEdgeResync), nullptr);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_EQ(r.state.liveEdgeUs, 8'000'000);
  EXPECT_EQ(r.state.seekableStartUs, 1'000'000);
}

TEST(PreviewLiveRules, NoResyncWhilePausedOrNotFollowingOrFinished) {
  ControllerState paused = Following();
  paused.state = PreviewState::Paused;
  auto r = PlaybackController::Handle(paused, LiveUpdate(20'000'000), 4'000'000);
  EXPECT_EQ(Find(r, PreviewEffectKind::EmitLiveEdgeResync), nullptr);
  ControllerState behind = Following();
  behind.atLiveEdge = false;
  r = PlaybackController::Handle(behind, LiveUpdate(20'000'000), 4'000'000);
  EXPECT_EQ(Find(r, PreviewEffectKind::EmitLiveEdgeResync), nullptr);
  ControllerState finished = Following();
  finished.isRecording = false;
  r = PlaybackController::Handle(finished, LiveUpdate(20'000'000), 4'000'000);
  EXPECT_EQ(Find(r, PreviewEffectKind::EmitLiveEdgeResync), nullptr);
}

TEST(PreviewLiveRules, PauseEndsFollowingAndPlayDoesNotStartIt) {
  auto r = PlaybackController::Handle(Following(), {PreviewInputKind::Pause}, 4'000'000);
  EXPECT_FALSE(r.state.atLiveEdge);
  r = PlaybackController::Handle(r.state, {PreviewInputKind::Play}, 4'000'000);
  EXPECT_EQ(r.state.state, PreviewState::Playing);
  EXPECT_FALSE(r.state.atLiveEdge);
  PreviewInput edge;
  edge.kind = PreviewInputKind::SeekLiveEdge;
  r = PlaybackController::Handle(r.state, edge, 4'000'000);
  EXPECT_TRUE(r.state.atLiveEdge);
}

TEST(PreviewLiveRules, AViewOrDecoderRestartKeepsFollowing) {
  auto r = PlaybackController::Handle(Following(), {PreviewInputKind::SurfaceAttached},
                                      4'000'000);
  EXPECT_TRUE(r.state.atLiveEdge);
  r = PlaybackController::Handle(Following(), {PreviewInputKind::RendererFailed},
                                 4'000'000, 1);
  EXPECT_EQ(r.state.state, PreviewState::Seeking);
  EXPECT_TRUE(r.state.atLiveEdge);
}

TEST(PreviewLiveRules, AnOfflineClipIgnoresLiveUpdates) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.seekableEndUs = 5'000'000;
  auto r = PlaybackController::Handle(s, LiveUpdate(9'000'000), 0);
  EXPECT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.seekableEndUs, 5'000'000);
}

TEST(PreviewLiveResync, AFinishedBufferEndsRecordingAndHasADuration) {
  auto live = LiveBuffer();
  AppendFrames(live.get(), 0, 60);
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  auto p = Create(live, opts, "vprev_finished");
  int64_t now = 0;
  p->SetClock(std::make_unique<TestClock>(&now));
  EXPECT_NE(p->SnapshotJson().find("\"durationMs\":null"), std::string::npos)
      << p->SnapshotJson();
  ASSERT_TRUE(live->Finish().ok);
  // The snapshot knows the duration as soon as the buffer finished (the end of
  // its stream can end playback before the next live check).
  EXPECT_EQ(JsonNumber(p->SnapshotJson(), "durationMs"),
            live->Info().seekableRange.endUs / 1000)
      << p->SnapshotJson();
  p->PumpOnce();
  EXPECT_FALSE(p->state().isRecording);
  EXPECT_EQ(JsonNumber(p->SnapshotJson(), "durationMs"),
            live->Info().seekableRange.endUs / 1000)
      << p->SnapshotJson();
  p->StopPump();
  p->Post({PreviewInputKind::Release}, 0);
}
