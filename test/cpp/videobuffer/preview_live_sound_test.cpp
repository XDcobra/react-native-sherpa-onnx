// Live previews with sound on fake time (preview_sim.h): a following preview
// holds at the edge and plays on; one behind a stalled producer holds at the
// stall and plays on in real time; the edge of a live buffer is where its
// newest frame ends, also right after a gap; a preview whose sound plays slower
// than real time falls behind, resyncs with its sound and never passes the
// edge by more than a frame; the clock goes on after a seek although the output
// reports a timestamp from before its flush.
#include "VideoRegistry.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "preview/PreviewPlayer.h"
#include "preview_sim.h"
#include "synth.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;
using preview_sim::SimOut;
using preview_sim::SimProducer;
using preview_sim::SimTime;
using preview_sim::Step;

namespace {

constexpr int64_t kFrameUs = 33333;

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

std::string Field(const std::string& json, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  const auto pos = json.find(k);
  if (pos == std::string::npos) return {};
  const auto end = json.find_first_of(",}", pos + k.size());
  return json.substr(pos + k.size(), end - pos - k.size());
}

std::shared_ptr<LiveVideoEntry> NewLive() {
  LiveVideoOptions lo;
  lo.ringUs = 30'000'000;
  lo.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(lo);
  EXPECT_TRUE(r.ok());
  return r.value;
}

struct Recorded {
  std::vector<std::pair<std::string, std::string>> events;
  int Count(const std::string& type) const {
    int n = 0;
    for (const auto& e : events) n += e.first == type;
    return n;
  }
  std::string States() const {
    std::string s;
    for (const auto& e : events) {
      if (e.first == "stateChanged") {
        s += Field(e.second, "state") + "@" +
             std::to_string(static_cast<int>(std::atof(Field(e.second, "positionUs").c_str()) / 1000)) +
             " ";
      }
    }
    return s;
  }
};

/** Events go to `rec` (the pump runs on the test's thread: no lock). */
void Record(Recorded* rec) {
  PreviewRegistry::Instance().SetEventSink(
      [rec](const std::string& type, const std::string&, const std::string& json) {
        rec->events.emplace_back(type, json);
      });
}

/**
 * A live preview with sound on `out`, on fake time, without a pump thread
 * (the test steps it), started where the options say and playing.
 */
std::shared_ptr<PreviewPlayer> PlayingLive(const char* id, std::shared_ptr<LiveVideoEntry> live,
                                           SimTime* t, std::unique_ptr<SimOut> out,
                                           const ControllerConfig& c) {
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller = c;
  opts.controller.isLive = true;
  auto p = std::make_shared<PreviewPlayer>(id, live, opts);
  p->StopPump();
  p->SetTimeSource(t->Source());
  p->TakeAudioRenderer(std::move(out));
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  // No view: the sound and the clock play on their own.
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  EXPECT_TRUE(p->Post(attach, p->state().positionUs).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  return p;
}

void Done(const std::shared_ptr<PreviewPlayer>& p, const std::shared_ptr<LiveVideoEntry>& live) {
  p->Post({PreviewInputKind::Release}, 0);
  PreviewRegistry::Instance().SetEventSink(nullptr);
  if (live) {
    (void)live->Finish();
    VideoRegistry::Instance().Release(live->id());
  }
}

}  // namespace

// ---- the edge of a live buffer ----

TEST(LiveEdge, AFrameAfterAGapEndsOneFrameAfterItNotOneGapAfterIt) {
  // The producer's picture stalls 1 s at 2 s (the stall clip): the frame at 3 s
  // is the newest; how long it lasts is not known yet, the frames before it say
  // a frame interval, not the gap. The edge never goes back when the next one
  // arrives.
  LiveVideoOptions lo;
  lo.ringUs = 30'000'000;
  lo.spool.mode = SpoolRetentionMode::None;
  auto live = LiveVideoEntry::Create(lo, "/tmp");
  ASSERT_TRUE(live->SetCodecConfig(VideoCodec::H264, {0, 0, 0, 1, 0x67}, test::DefaultTrack()).ok);
  std::vector<int64_t> pts;
  for (int i = 0; i <= 60; ++i) pts.push_back(i * kFrameUs);  // 0 .. 2 s
  for (int i = 90; i <= 95; ++i) pts.push_back(i * kFrameUs);  // 3 s on
  int64_t lastEdge = 0;
  std::string trace;
  for (size_t i = 0; i < pts.size(); ++i) {
    auto p = FakeDecoderBackend::MakePacket(static_cast<int64_t>(i), pts[i], pts[i],
                                            i == 0 || i == 61 ? kSampleKey : 0);
    ASSERT_TRUE(live->AppendPacket(p).ok);
    const int64_t edge = live->LiveEdgeUs();
    trace += std::to_string(pts[i] / 1000) + "->" + std::to_string(edge / 1000) + " ";
    EXPECT_LE(edge, pts[i] + kFrameUs + 1) << "more than a frame past the newest frame: " << trace;
    EXPECT_GE(edge, lastEdge) << "the edge went back: " << trace;
    EXPECT_EQ(live->Info().liveEdgeUs, edge);
    EXPECT_EQ(live->SeekableRangeUs().endUs, edge);
    lastEdge = edge;
  }
  EXPECT_EQ(live->LiveEdgeUs(), 95 * kFrameUs + kFrameUs);
}

TEST(LiveEdge, WithBFramesTheEdgeIsOneFrameAfterTheNewestFrame) {
  // Decode order I0 P3 B1 B2 P6 B4 B5 ...: the newest presentation frame
  // arrives before the ones it follows; the edge is one frame after it.
  LiveVideoOptions lo;
  lo.ringUs = 30'000'000;
  lo.spool.mode = SpoolRetentionMode::None;
  auto live = LiveVideoEntry::Create(lo, "/tmp");
  ASSERT_TRUE(live->SetCodecConfig(VideoCodec::H264, {0, 0, 0, 1, 0x67}, test::DefaultTrack()).ok);
  std::vector<int> order = {0};
  for (int g = 0; g < 10; ++g) {
    order.push_back(3 * g + 3);
    order.push_back(3 * g + 1);
    order.push_back(3 * g + 2);
  }
  int newest = 0;
  int64_t lastEdge = 0;
  std::string trace;
  for (size_t i = 0; i < order.size(); ++i) {
    const int64_t pts = order[i] * kFrameUs;
    const int64_t dts = static_cast<int64_t>(i) * kFrameUs - kFrameUs;
    auto p = FakeDecoderBackend::MakePacket(static_cast<int64_t>(i), pts, dts,
                                            i == 0 ? kSampleKey : 0);
    ASSERT_TRUE(live->AppendPacket(p).ok);
    newest = std::max(newest, order[i]);
    const int64_t edge = live->LiveEdgeUs();
    trace += std::to_string(order[i]) + "->" + std::to_string(edge / kFrameUs) + " ";
    if (i >= 3) {
      EXPECT_LE(edge, newest * kFrameUs + kFrameUs + 1)
          << "more than a frame past the newest frame: " << trace;
      EXPECT_GE(edge, lastEdge) << "the edge went back: " << trace;
    }
    lastEdge = edge;
  }
}

TEST(LiveEdge, AFinishedBFrameBufferEndsOneFrameAfterItsLatestFrame) {
  // The 5 s B-frame clip (30 fps, the latest frame at 4.967 s, delivered
  // before the two before it): the end is 5.000 s. The old end, the last
  // delivered frame plus its step, read 5.033 s.
  auto live = NewLive();
  LiveIngestOptions fast;
  fast.includeAudio = false;
  ASSERT_TRUE(LiveIngest::Run(Fixture("h264_720p_5s_b.mp4").c_str(), live.get(), fast).ok);
  ASSERT_TRUE(live->Finish().ok);
  const VideoBufferInfo info = live->Info();
  EXPECT_NEAR(static_cast<double>(info.seekableRange.endUs), 5'000'000.0, 1.0);
  EXPECT_EQ(info.liveEdgeUs, info.seekableRange.endUs);
  VideoRegistry::Instance().Release(live->id());
}

// ---- a following preview with sound: hold at the edge, play on ----

TEST(LiveAudioHold, AFollowingPreviewWithSoundBuffersAtTheEdgeAndPlaysOn) {
  // A realtime producer with sound; the preview follows 50 ms behind it, so it
  // reaches the edge between packets and must hold there, then play on.
  Recorded rec;
  Record(&rec);
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_h264_aac.mp4"), live.get());
  ASSERT_TRUE(prod.opened().ok) << prod.opened().errorMessage;
  const int64_t start = t.Now();
  while (t.Now() - start < 500'000'000LL) {
    t.AdvanceUs(5000);
    prod.Feed((t.Now() - start) / 1000);
  }
  ASSERT_NE(live->audioTrack(), nullptr);
  auto out = std::make_unique<SimOut>(&t);
  SimOut* o = out.get();
  ControllerConfig c;
  c.liveStartAtEdge = true;
  c.liveTargetLatencyUs = 50'000;
  c.liveMaxLatencyUs = 3'000'000;
  auto p = PlayingLive("vprev_sim_hold", live, &t, std::move(out), c);
  const int64_t pos0 = p->state().positionUs;
  int64_t maxPastEdgeUs = INT64_MIN;
  const int64_t playNs = t.Now();
  while (t.Now() - playNs < 2'500'000'000LL) {
    Step(t, p.get(), &prod, start);
    maxPastEdgeUs = std::max(maxPastEdgeUs, p->state().positionUs - live->LiveEdgeUs());
  }
  const int64_t played = p->state().positionUs - pos0;
  bool buffered = false, playedOn = false;
  for (const auto& e : rec.events) {
    if (e.first != "stateChanged") continue;
    if (Field(e.second, "state") == "\"buffering\"") buffered = true;
    if (buffered && Field(e.second, "state") == "\"playing\"") playedOn = true;
  }
  const std::string seq = rec.States();
  Done(p, live);
  EXPECT_TRUE(buffered) << "held at the edge with sound: " << seq;
  EXPECT_TRUE(playedOn) << "played on (sound restarted) when frames arrived: " << seq;
  EXPECT_GE(o->starts, 2);
  EXPECT_LE(maxPastEdgeUs, kFrameUs + 1) << "never past the edge by more than a frame";
  // Holds of up to 300 ms and the output's restarts: it keeps going.
  EXPECT_GT(played, 1'800'000) << seq;
  EXPECT_LT(played, 2'550'000) << seq;
}

// ---- a stalled producer with sound: hold, play on, real-time speed after ----

TEST(LiveAudioStall, APreviewWithSoundHoldsAtTheStallAndPlaysOnInRealTime) {
  // The picture stalls 1 s at 2 s (that frame lasts 1 s); the sound goes on
  // with continuing timestamps once the producer delivers again.
  Recorded rec;
  Record(&rec);
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_stall_h264_aac.mp4"), live.get());
  ASSERT_TRUE(prod.opened().ok) << prod.opened().errorMessage;
  const int64_t start = t.Now();
  while (t.Now() - start < 400'000'000LL) {
    t.AdvanceUs(5000);
    prod.Feed((t.Now() - start) / 1000);
  }
  ASSERT_NE(live->audioTrack(), nullptr);
  ControllerConfig c;
  c.liveStartAtEdge = true;
  c.liveTargetLatencyUs = 50'000;
  c.liveMaxLatencyUs = 2'050'000;
  auto p = PlayingLive("vprev_sim_stall", live, &t, std::make_unique<SimOut>(&t), c);
  int64_t maxPastEdgeUs = INT64_MIN;
  struct Sample {
    int64_t ns;
    int64_t pos;
    PreviewState state;
  };
  std::vector<Sample> samples;
  const int64_t playNs = t.Now();
  while (t.Now() - playNs < 4'500'000'000LL) {
    Step(t, p.get(), &prod, start);
    maxPastEdgeUs = std::max(maxPastEdgeUs, p->state().positionUs - live->LiveEdgeUs());
    samples.push_back({t.Now(), p->state().positionUs, p->state().state});
  }
  double heldAt = -1;
  for (const auto& e : rec.events) {
    if (e.first == "stateChanged" && Field(e.second, "state") == "\"buffering\"") {
      const double at = std::atof(Field(e.second, "positionUs").c_str());
      // The hold at the stall (one at the start, 50 ms behind the edge, may come first).
      if (heldAt < 0 && at >= 1'900'000.0) heldAt = at;
    }
  }
  const std::string seq = rec.States();
  const int resyncs = rec.Count("liveEdgeResynced");
  Done(p, live);
  EXPECT_GE(heldAt, 1'900'000.0) << "held at the stalled frame: " << seq;
  EXPECT_LE(heldAt, 2'034'000.0) << seq;
  EXPECT_EQ(resyncs, 0) << seq;
  EXPECT_LE(maxPastEdgeUs, kFrameUs + 1) << "never past the edge by more than a frame";
  // The speed after it played on: from the first sample playing past the
  // stall to the last one.
  const Sample* from = nullptr;
  for (const auto& s : samples) {
    if (s.state == PreviewState::Playing && s.pos > 2'100'000) {
      from = &s;
      break;
    }
  }
  ASSERT_NE(from, nullptr) << "it played on past the stall: " << seq;
  const Sample& last = samples.back();
  ASSERT_GT(last.ns - from->ns, 500'000'000LL) << seq;
  const double rate = static_cast<double>(last.pos - from->pos) / ((last.ns - from->ns) / 1000.0);
  EXPECT_GT(rate, 0.97) << "slower than real time after the hold: " << seq;
  EXPECT_LT(rate, 1.03) << seq;
}

// ---- a resync with sound: slow output, a producer whose last frame follows a gap ----

TEST(LiveResyncWithSound, ASlowOutputFallsBehindResyncsWithSoundAndNeverPassesTheEdge) {
  // The emulator under load: its sound plays at 0.75 times real time, so a
  // following preview falls behind the producer. The producer's picture
  // stalls 1 s at 2 s and its last frame is the one at 3 s (the buffer still
  // records). The preview passes its maximum latency, goes back to the edge
  // with its sound, and is never past the real edge (the newest frame plus a
  // frame) by more than a frame, while it seeks or plays.
  Recorded rec;
  Record(&rec);
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_gapend_h264_aac.mp4"), live.get());
  ASSERT_TRUE(prod.opened().ok) << prod.opened().errorMessage;
  const int64_t start = t.Now();
  while (t.Now() - start < 400'000'000LL) {
    t.AdvanceUs(5000);
    prod.Feed((t.Now() - start) / 1000);
  }
  ControllerConfig c;
  c.liveStartAtEdge = true;
  c.liveTargetLatencyUs = 50'000;
  c.liveMaxLatencyUs = 500'000;
  auto p = PlayingLive("vprev_sim_resync", live, &t, std::make_unique<SimOut>(&t, 0.75), c);
  int64_t worstUs = INT64_MIN;
  std::string worst;
  const int64_t playNs = t.Now();
  while (t.Now() - playNs < 4'000'000'000LL) {
    Step(t, p.get(), &prod, start);
    const int64_t realEdge = prod.newestPtsUs() + kFrameUs;
    const int64_t past = p->state().positionUs - realEdge;
    if (past > worstUs) {
      worstUs = past;
      worst = std::string(PreviewStateName(p->state().state)) + " at " +
              std::to_string(p->state().positionUs / 1000) + " ms, real edge " +
              std::to_string(realEdge / 1000) + " ms";
    }
  }
  std::string resync;
  for (const auto& e : rec.events) {
    if (e.first == "liveEdgeResynced") resync = e.second;
  }
  const bool sound = p->state().audioPlayable && !p->state().noAudio;
  const int64_t finalPos = p->state().positionUs;
  const std::string seq = rec.States();
  Done(p, live);
  EXPECT_FALSE(resync.empty()) << "it fell behind and resynced: " << seq;
  EXPECT_LE(std::atof(Field(resync, "newUs").c_str()), 3'000'000.0 + kFrameUs)
      << resync << " " << seq;
  EXPECT_TRUE(sound) << "the resync kept the sound";
  EXPECT_LE(worstUs, kFrameUs + 1) << "past the real edge: " << worst << " " << seq;
  // Held at the newest frame at the end.
  EXPECT_GE(finalPos, 2'900'000) << seq;
  EXPECT_LE(finalPos, 3'000'000 + kFrameUs) << seq;
}

TEST(LiveResyncWithSound, WithAViewTheResyncShowsTheNewestFrameOnceAndHolds) {
  // The device check's case: a view shows the resync's frame. The frame
  // nearest to edge - 50 ms is the one at 3 s (the 2 s one lasts 1 s): the
  // preview shows it, holds there and does not resync again.
  Recorded rec;
  Record(&rec);
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_gapend_h264_aac.mp4"), live.get());
  ASSERT_TRUE(prod.opened().ok) << prod.opened().errorMessage;
  const int64_t start = t.Now();
  while (t.Now() - start < 400'000'000LL) {
    t.AdvanceUs(5000);
    prod.Feed((t.Now() - start) / 1000);
  }
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = true;
  opts.controller.liveTargetLatencyUs = 50'000;
  opts.controller.liveMaxLatencyUs = 500'000;
  auto p = std::make_shared<PreviewPlayer>("vprev_sim_resync_view", live, opts);
  p->StopPump();
  p->SetTimeSource(t.Source());
  p->TakeAudioRenderer(std::make_unique<SimOut>(&t));
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  preview_sim::SimVideo* view = nullptr;
  ASSERT_TRUE(p->AttachVideo([&view](const sherpa_onnx::codec::Provider*,
                                     const VideoTrackInfo&, Status* st) {
                 *st = Status::Ok();
                 auto r = std::make_unique<preview_sim::SimVideo>();
                 view = r.get();
                 return r;
               }).ok);
  ASSERT_NE(view, nullptr);
  for (int i = 0; i < 20; ++i) Step(t, p.get(), &prod, start);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  int64_t worstUs = INT64_MIN;
  const int64_t playNs = t.Now();
  while (t.Now() - playNs < 4'000'000'000LL) {
    Step(t, p.get(), &prod, start);
    worstUs = std::max(worstUs, p->state().positionUs - (prod.newestPtsUs() + kFrameUs));
  }
  const int resyncs = rec.Count("liveEdgeResynced");
  const int64_t finalPos = p->state().positionUs;
  const std::vector<int64_t> shown = view->shown;
  const std::string seq = rec.States();
  Done(p, live);
  std::string frames;
  for (int64_t f : shown) frames += std::to_string(f / 1000) + " ";
  EXPECT_EQ(resyncs, 1) << seq << " shown: " << frames;
  ASSERT_FALSE(shown.empty());
  EXPECT_EQ(shown.back(), 3'000'000) << frames;
  EXPECT_LE(worstUs, kFrameUs + 1) << seq;
  EXPECT_GE(finalPos, 2'990'000) << seq;
  EXPECT_LE(finalPos, 3'000'000 + kFrameUs) << seq;
}

// ---- a following preview whose buffer finishes while it holds ----

namespace {

struct FinishRun {
  std::string seq;
  int changesAfterFinish = 0;
  PreviewState state = PreviewState::Idle;
  int64_t positionUs = 0;
  int64_t endUs = 0;
  int ended = 0;
};

/**
 * The harness' live_follow_then_finish on fake time: a clip with sound put in
 * at once, a preview following its edge with a view (`eosAtClock`: the end of
 * the picture comes when the clock reaches the last frame queued), holding at
 * the newest frame; then the buffer finishes. `pumpStepUs` is the pump period
 * (a loaded device pumps late).
 */
FinishRun FollowThenFinish(int64_t pumpStepUs, int eosAfterDrains = 0,
                           int64_t finishAfterUs = 0) {
  FinishRun out;
  Recorded rec;
  Record(&rec);
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_h264_aac.mp4"), live.get());
  EXPECT_TRUE(prod.opened().ok);
  prod.Feed(60'000'000);  // all of it at once; the buffer keeps recording
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = true;
  opts.controller.liveTargetLatencyUs = 500'000;
  opts.controller.liveMaxLatencyUs = 2'500'000;
  auto p = std::make_shared<PreviewPlayer>("vprev_sim_finish", live, opts);
  p->StopPump();
  p->SetTimeSource(t.Source());
  p->TakeAudioRenderer(std::make_unique<SimOut>(&t));
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  EXPECT_TRUE(p->AttachVideo([eosAfterDrains](const sherpa_onnx::codec::Provider*,
                                              const VideoTrackInfo&, Status* st) {
                *st = Status::Ok();
                auto r = std::make_unique<preview_sim::SimVideo>();
                r->eosAtClock = true;
                r->eosAfterDrains = eosAfterDrains;
                return r;
              }).ok);
  auto pump = [&](int64_t forUs) {
    for (int64_t done = 0; done < forUs; done += pumpStepUs) {
      t.AdvanceUs(pumpStepUs);
      p->PumpOnce();
    }
  };
  pump(300'000);
  EXPECT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  pump(2'000'000 + finishAfterUs);  // plays into the newest frame and holds there
  EXPECT_EQ(p->state().state, PreviewState::Buffering);
  const size_t before = rec.events.size();
  EXPECT_TRUE(live->Finish().ok);
  pump(4'000'000);
  for (size_t i = before; i < rec.events.size(); ++i) {
    if (rec.events[i].first == "stateChanged") ++out.changesAfterFinish;
  }
  out.ended = rec.Count("ended");
  out.seq = rec.States();
  out.state = p->state().state;
  out.positionUs = p->state().positionUs;
  {
    // The end of the clip: the picture's or the sound's, whichever is later
    // (the end waits for the sound to play out).
    const VideoBufferInfo info = live->Info();
    out.endUs = std::max(info.seekableRange.endUs, info.audioRange.endUs);
  }
  Done(p, live);
  return out;
}

}  // namespace

TEST(LiveFinish, AFollowingPreviewThatHoldsEndsWhenTheBufferFinishes) {
  // Round O's emulator run (and once on the simulator): after the finish the
  // preview went playing on to 22963 ms of an 8000 ms buffer and never ended.
  // Each pump period from a quiet device (5 ms) to a loaded one (40 ms).
  for (int64_t stepUs : {5'000, 10'000, 20'000, 40'000}) {
    const FinishRun r = FollowThenFinish(stepUs);
    EXPECT_EQ(r.ended, 1) << "pump " << stepUs << " us: " << r.seq;
    EXPECT_EQ(r.state, PreviewState::Ended) << "pump " << stepUs << " us: " << r.seq;
    // Ended at the end: the clock runs on while the output plays out the sound
    // it holds (tens of ms), not on and on.
    EXPECT_LE(r.positionUs, r.endUs + 100'000) << "pump " << stepUs << " us: " << r.seq;
    // Out of the hold once, not back and forth while the controller still
    // thinks the buffer records.
    EXPECT_LE(r.changesAfterFinish, 2) << "pump " << stepUs << " us: " << r.seq;
  }
}

TEST(LiveFinish, NoPumpTimingLeavesAHeldPreviewPlayingPastTheEnd) {
  // The end of the picture comes some drains after the feeder signals it (a
  // decoder still emptying), the pump runs late, the finish lands anywhere in
  // the live refresh's 100 ms: every combination ends at the end.
  std::string hung;
  int runs = 0;
  // (A wider grid, 4 pump periods x 21 delays x 20 offsets, also ended on the
  // code before the fix: the device hang was not reproduced on fake time.)
  for (int64_t stepUs : {5'000, 20'000, 40'000}) {
    for (int delay = 0; delay <= 8; ++delay) {
      for (int64_t offsetUs = 0; offsetUs < 100'000; offsetUs += 10'000) {
        const FinishRun r = FollowThenFinish(stepUs, delay, offsetUs);
        ++runs;
        // Ended, and not later than the picture's delayed end allows.
        const int64_t lateUs = (delay + 2) * stepUs + 100'000;
        if (r.ended != 1 || r.state != PreviewState::Ended || r.positionUs > r.endUs + lateUs) {
          hung += "[pump " + std::to_string(stepUs / 1000) + " ms, eos after " +
                  std::to_string(delay) + " drains, finish +" +
                  std::to_string(offsetUs / 1000) + " ms: " + PreviewStateName(r.state) +
                  " at " + std::to_string(r.positionUs / 1000) + " ms] ";
        }
      }
    }
  }
  EXPECT_TRUE(hung.empty()) << runs << " runs; did not end: " << hung;
}

// ---- the progress event: the edge at the event's time ----

TEST(LiveProgress, TheEventCarriesTheEdgeAtItsTime) {
  // smoothPosition moves the position and the edge of a progress event on from
  // its nativeTimestampMs: both must be of that time.
  SimTime t;
  auto live = NewLive();
  SimProducer prod(Fixture("av_h264_aac.mp4"), live.get(), /*audio=*/false);
  ASSERT_TRUE(prod.opened().ok) << prod.opened().errorMessage;
  const int64_t start = t.Now();
  while (t.Now() - start < 400'000'000LL) {
    t.AdvanceUs(5000);
    prod.Feed((t.Now() - start) / 1000);
  }
  std::vector<std::pair<double, double>> seen;  // reported, real
  PreviewRegistry::Instance().SetEventSink(
      [&](const std::string& type, const std::string&, const std::string& json) {
        if (type != "progress") return;
        seen.emplace_back(std::atof(Field(json, "liveEdgeUs").c_str()),
                          static_cast<double>(live->LiveEdgeUs()));
      });
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = true;
  opts.controller.liveTargetLatencyUs = 300'000;
  opts.controller.liveMaxLatencyUs = 3'000'000;
  auto p = std::make_shared<PreviewPlayer>("vprev_sim_progress", live, opts);
  p->StopPump();
  p->SetTimeSource(t.Source());
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput attach;
  attach.kind = PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, p->state().positionUs).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, p->state().positionUs).status.ok);
  const int64_t playNs = t.Now();
  while (t.Now() - playNs < 2'000'000'000LL) Step(t, p.get(), &prod, start);
  Done(p, live);
  ASSERT_GE(seen.size(), 5u);
  std::string trace;
  int off = 0;
  for (const auto& s : seen) {
    trace += std::to_string(static_cast<int>(s.first)) + "/" +
             std::to_string(static_cast<int>(s.second)) + " ";
    off += std::abs(s.first - s.second) > 0.5;
  }
  EXPECT_EQ(off, 0) << "reported / real edge at the event: " << trace;
}

// ---- after a seek, an output that still reports its pre-flush timestamp ----

TEST(PreviewAudioClock, TheClockGoesOnAfterASeekWhenTheOutputReportsAPreFlushTimestamp) {
  // Some outputs report the timestamp from before a flush for a while after
  // it (AudioTrack.getTimestamp on some devices). The clock must neither jump
  // ahead of the sound written since the seek nor stand still behind it.
  SimTime t;
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto p = std::make_shared<PreviewPlayer>("vprev_sim_stale_ts", entry, opts);
  p->StopPump();
  p->SetTimeSource(t.Source());
  auto out = std::make_unique<SimOut>(&t);
  out->timestamps = true;
  out->staleTimestampAfterFlush = true;
  p->TakeAudioRenderer(std::move(out));
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 0;
  ASSERT_TRUE(p->Post(seek, 0).status.ok);
  ASSERT_TRUE(p->Post({PreviewInputKind::Play}, 0).status.ok);
  for (int i = 0; i < 300; ++i) Step(t, p.get(), nullptr, 0);  // 1.5 s
  const int64_t before = p->state().positionUs;
  EXPECT_GT(before, 1'300'000);
  seek.tUs = 500'000;
  ASSERT_TRUE(p->Post(seek, p->state().positionUs).status.ok);
  ASSERT_EQ(p->state().state, PreviewState::Playing);
  std::string trace;
  int64_t maxAheadUs = INT64_MIN;
  for (int i = 1; i <= 200; ++i) {  // 1 s
    Step(t, p.get(), nullptr, 0);
    // Never ahead of real time since the seek (a pre-flush timestamp is
    // seconds ahead of what was written since).
    maxAheadUs = std::max(maxAheadUs, p->state().positionUs - (500'000 + i * 5000));
    if (i % 20 == 0) trace += std::to_string(p->state().positionUs / 1000) + " ";
  }
  const int64_t moved = p->state().positionUs - 500'000;
  p->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
  EXPECT_LE(maxAheadUs, kFrameUs) << trace;
  EXPECT_GT(moved, 900'000) << "the clock stood still after the seek: " << trace;
}
