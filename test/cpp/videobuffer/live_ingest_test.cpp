// A file ingest into a live buffer runs off the bridge's queue now, so a
// finalize or a release can reach it while it runs: a finalize stops it (what
// is in stays), a release stops it with VIDEO_BUFFER_NOT_FOUND, and a second
// ingest into the same buffer is refused while one runs.
#include "VideoRegistry.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

// 5 s of H.264 (B-frames), 30 fps.
const char* kClip = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";

std::shared_ptr<LiveVideoEntry> NewLive() {
  LiveVideoOptions opts;
  opts.ringSeconds = 30;
  opts.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(opts);
  EXPECT_TRUE(r.ok());
  return r.value;
}

LiveIngestOptions Realtime() {
  LiveIngestOptions o;
  o.pacing = IngestPacing::Realtime;
  o.includeAudio = false;
  return o;
}

int64_t MsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - t0)
      .count();
}

}  // namespace

TEST(LiveIngestStop, AFinalizeStopsARealtimeIngestWithoutAnError) {
  auto live = NewLive();
  const auto t0 = std::chrono::steady_clock::now();
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  ASSERT_TRUE(live->Finish().ok);
  const Status st = run.get();
  EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_LT(MsSince(t0), 1500) << "stops at once, not after the 5 s clip";
  const int64_t frames = live->Info().frameCount;
  EXPECT_GT(frames, 0);
  EXPECT_LT(frames, 150) << "what came in before the finalize stays";
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveIngestStop, AReleaseStopsARealtimeIngest) {
  auto live = NewLive();
  const auto t0 = std::chrono::steady_clock::now();
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  ASSERT_TRUE(VideoRegistry::Instance().Release(live->id()));
  const Status st = run.get();
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrBufferNotFound);
  EXPECT_LT(MsSince(t0), 1500);
}

TEST(LiveIngestStop, ASecondIngestIntoTheSameBufferIsRefusedWhileOneRuns) {
  auto live = NewLive();
  auto first = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  LiveIngestOptions fast;
  fast.includeAudio = false;
  const Status second = LiveIngest::Run(kClip, live.get(), fast);
  EXPECT_FALSE(second.ok);
  EXPECT_EQ(second.errorCode, kErrInvalidState);
  ASSERT_TRUE(live->Finish().ok);
  EXPECT_TRUE(first.get().ok);
  // Into a finished buffer: refused as before.
  const Status late = LiveIngest::Run(kClip, live.get(), fast);
  EXPECT_FALSE(late.ok);
  EXPECT_EQ(late.errorCode, kErrInvalidState);
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveIngestStop, AnAsFastIngestStillDeliversTheWholeClip) {
  auto live = NewLive();
  LiveIngestOptions fast;
  fast.includeAudio = false;
  const Status st = LiveIngest::Run(kClip, live.get(), fast);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(live->Info().frameCount, 150);
  EXPECT_EQ(live->state(), VideoBufferState::Recording);
  VideoRegistry::Instance().Release(live->id());
}

// ---- a following preview WITH sound holds at the live edge too ----

namespace {

int64_t HostNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/** An output that plays in real time (at most 250 ms ahead), holds when paused. */
class RealTimeOut : public preview::IAudioRenderer {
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
    ++starts_;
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
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    if (rate_ / 4 - (written_ - head_) < frames) return 0;
    written_ += frames;
    return frames;
  }
  void Close() override {}
  int64_t HeadPosition() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_;
  }
  int64_t FramesWritten() override {
    std::lock_guard<std::mutex> l(mu_);
    return written_;
  }
  int starts() {
    std::lock_guard<std::mutex> l(mu_);
    return starts_;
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
  int rate_ = 48000;
  int64_t written_ = 0, head_ = 0, lastNs_ = 0, carry_ = 0;
  int starts_ = 0;
};

std::string Field(const std::string& json, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  const auto pos = json.find(k);
  if (pos == std::string::npos) return {};
  const auto end = json.find_first_of(",}", pos + k.size());
  return json.substr(pos + k.size(), end - pos - k.size());
}

}  // namespace

TEST(LiveAudioHold, AFollowingPreviewWithSoundBuffersAtTheEdgeAndPlaysOn) {
  // A realtime producer with sound; the preview follows 50 ms behind it, so
  // it reaches the edge between packets and must hold there, then play on.
  auto live = NewLive();
  LiveIngestOptions rt;
  rt.pacing = IngestPacing::Realtime;
  rt.includeAudio = true;
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run("test/fixtures/videobuffer/av_h264_aac.mp4", live.get(), rt);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  ASSERT_NE(live->audioTrack(), nullptr);
  std::mutex evMu;
  std::vector<std::string> states;
  preview::PreviewRegistry::Instance().SetEventSink(
      [&](const std::string& type, const std::string&, const std::string& json) {
        if (type != "stateChanged") return;
        std::lock_guard<std::mutex> l(evMu);
        states.push_back(Field(json, "state"));
      });
  preview::PreviewPlayerOptions opts;
  opts.audioDecision = preview::AudioDecision::Track;
  opts.controller.isLive = true;
  opts.controller.liveStartAtEdge = true;
  opts.controller.liveTargetLatencyUs = 50'000;
  opts.controller.liveMaxLatencyUs = 3'000'000;
  auto p = std::make_shared<preview::PreviewPlayer>("vprev_audio_hold", live, opts);
  auto out = std::make_unique<RealTimeOut>();
  RealTimeOut* o = out.get();
  p->TakeAudioRenderer(std::move(out));
  ASSERT_TRUE(p->Post({preview::PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(p->Post({preview::PreviewInputKind::Prepared}, 0).status.ok);
  // No view: the sound and the clock play on their own (the pump thread runs).
  preview::PreviewInput attach;
  attach.kind = preview::PreviewInputKind::SurfaceAttached;
  ASSERT_TRUE(p->Post(attach, p->state().positionUs).status.ok);
  ASSERT_TRUE(p->Post({preview::PreviewInputKind::Play}, p->state().positionUs).status.ok);
  double maxPastEdgeMs = -1e9;
  double firstMs = -1, lastMs = -1;
  std::string trace;
  const int64_t t0 = HostNs();
  const int64_t until = t0 + 2'500'000'000LL;
  int n = 0;
  while (HostNs() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const std::string snap = p->SnapshotJson();
    const double pos = std::atof(Field(snap, "positionMs").c_str());
    const double edge = live->LiveEdgeUs() / 1000.0;
    maxPastEdgeMs = std::max(maxPastEdgeMs, pos - edge);
    if (firstMs < 0) firstMs = pos;
    lastMs = pos;
    if (n++ % 5 == 0) {
      trace += std::to_string((HostNs() - t0) / 1000000) + "ms:" +
               std::to_string(static_cast<int>(pos)) + "/" +
               std::to_string(static_cast<int>(edge)) + Field(snap, "state") + " ";
    }
  }
  ASSERT_TRUE(live->Finish().ok);
  EXPECT_TRUE(run.get().ok);
  p->StopPump();
  p->Post({preview::PreviewInputKind::Release}, 0);
  preview::PreviewRegistry::Instance().SetEventSink(nullptr);
  bool buffered = false, playedOn = false;
  {
    std::lock_guard<std::mutex> l(evMu);
    for (size_t i = 0; i < states.size(); ++i) {
      if (states[i] == "\"buffering\"") buffered = true;
      if (buffered && states[i] == "\"playing\"") playedOn = true;
    }
  }
  EXPECT_TRUE(buffered) << "held at the edge with sound";
  EXPECT_TRUE(playedOn) << "played on (sound restarted) when frames arrived";
  EXPECT_GE(o->starts(), 2);
  EXPECT_LE(maxPastEdgeMs, 34.0) << "never past the edge by more than a frame";
  std::string seq;
  {
    std::lock_guard<std::mutex> l(evMu);
    for (const auto& s : states) seq += s + " ";
  }
  // Two holds of up to 300 ms each and the output's restart: it keeps going.
  EXPECT_GT(lastMs - firstMs, 1000.0) << "it played on: " << seq << trace;
  VideoRegistry::Instance().Release(live->id());
}
