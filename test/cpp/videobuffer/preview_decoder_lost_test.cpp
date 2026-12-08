// A picture renderer whose decoder lost its session (VideoToolbox, the background)
// reports it through TakeFailure, off the feeder's stack. The player handles it as a
// renderer failure: it seeks from a keyframe and plays on; a decoder that keeps failing
// ends in an error event that names the decode failure.
#include "VideoRegistry.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

int64_t NowNsHost() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

struct Probe {
  std::atomic<int> submits{0};
  std::atomic<int> flushes{0};
  std::atomic<int> failuresTaken{0};
  // Submits count (and can fail) only once the test thread has posted its last input: a
  // decoder that fails on every submit may otherwise take the player into Error from the
  // pump thread before the test's own Seek or Play arrives, and Error rejects both.
  std::atomic<bool> armed{false};
};

/**
 * Shows a frame per submit. From the `lostAt`-th armed submit on it loses its decoder
 * session: once (`always` false, the decoder was opened again) or on every submit.
 */
class LosingVideo : public IVideoRenderer {
 public:
  LosingVideo(std::shared_ptr<Probe> probe, int lostAt, bool always)
      : probe_(std::move(probe)), lostAt_(lostAt), always_(always) {}
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    const int n = probe_->armed.load() ? ++probe_->submits : 0;
    if (n > 0 && ((n == lostAt_) || (always_ && n > lostAt_))) {
      std::lock_guard<std::mutex> l(mu_);
      failure_ = Status::Fail(kErrDecodeFailed, "the decoder session was lost");
      return *failure_;
    }
    if (display && !shown_) {
      shown_ = true;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {
    ++probe_->flushes;
    shown_ = false;
  }
  void SignalEos(uint64_t gen) override {
    if (onEos) onEos(gen);
  }
  bool TakeFailure(Status* out) override {
    std::lock_guard<std::mutex> l(mu_);
    if (!failure_) return false;
    *out = *failure_;
    failure_.reset();
    ++probe_->failuresTaken;
    return true;
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  std::shared_ptr<Probe> probe_;
  int lostAt_;
  bool always_;
  bool shown_ = false;
  std::mutex mu_;
  std::optional<Status> failure_;
};

struct Session {
  std::shared_ptr<VideoEntry> entry;
  std::shared_ptr<PreviewPlayer> player;
  std::vector<std::string> events;
  std::mutex mu;
};

void Start(Session* run, std::shared_ptr<Probe> probe, int lostAt, bool always) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  run->entry = opened.value;
  PreviewRegistry::Instance().SetEventSink(
      [run](const std::string& type, const std::string&, const std::string& json) {
        std::lock_guard<std::mutex> l(run->mu);
        run->events.push_back(type + " " + json);
      });
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  run->player = std::make_shared<PreviewPlayer>("vprev_decoder_lost", run->entry, opts);
  ASSERT_TRUE(run->player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(run->player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  run->player->TakeVideoRenderer(std::make_unique<LosingVideo>(probe, lostAt, always));
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  run->player->Post(attached, 0);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 0;
  seek.mode = SeekMode::Accurate;
  ASSERT_TRUE(run->player->Post(seek, 0).status.ok);
  ASSERT_TRUE(run->player->Post({PreviewInputKind::Play}, 0).status.ok);
  probe->armed = true;
}

void Stop(Session* run) {
  run->player->Post({PreviewInputKind::Release}, 0);
  run->player.reset();
  PreviewRegistry::Instance().SetEventSink(nullptr);
  VideoRegistry::Instance().Release(run->entry->id());
}

bool WaitFor(const std::function<bool()>& done, int seconds) {
  const int64_t deadline = NowNsHost() + static_cast<int64_t>(seconds) * 1'000'000'000LL;
  while (!done() && NowNsHost() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return done();
}

}  // namespace

TEST(PreviewDecoderLost, ALostSessionSeeksFromAKeyframeAndPlaysOn) {
  auto probe = std::make_shared<Probe>();
  Session run;
  Start(&run, probe, /*lostAt=*/5, /*always=*/false);
  ASSERT_NE(run.player, nullptr);
  ASSERT_TRUE(WaitFor([&] { return run.player->state().state == PreviewState::Ended; }, 15))
      << "state " << static_cast<int>(run.player->state().state);
  EXPECT_EQ(probe->failuresTaken.load(), 1);
  // The initial seek and the one that restarted the feed after the loss.
  EXPECT_GE(probe->flushes.load(), 2);
  {
    std::lock_guard<std::mutex> l(run.mu);
    for (const auto& e : run.events) EXPECT_EQ(e.rfind("error", 0), std::string::npos) << e;
  }
  Stop(&run);
}

TEST(PreviewDecoderLost, ADecoderThatKeepsFailingEndsInAnErrorThatNamesIt) {
  auto probe = std::make_shared<Probe>();
  Session run;
  Start(&run, probe, /*lostAt=*/5, /*always=*/true);
  ASSERT_NE(run.player, nullptr);
  ASSERT_TRUE(WaitFor([&] { return run.player->state().state == PreviewState::Error; }, 15))
      << "state " << static_cast<int>(run.player->state().state);
  std::string error;
  {
    std::lock_guard<std::mutex> l(run.mu);
    for (const auto& e : run.events) {
      if (e.rfind("error", 0) == 0) error = e;
    }
  }
  EXPECT_NE(error.find("VIDEO_DECODE_FAILED"), std::string::npos) << error;
  Stop(&run);
}
