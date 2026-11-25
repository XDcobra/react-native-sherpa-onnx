// The end of a preview that has no video renderer (view unmounted): the sound the
// output still buffers when the feeder reports its end is played before the player
// reaches Ended and pauses the output.
#include "VideoRegistry.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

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

/**
 * A streaming output that plays in real time: it takes at most `kBufferMs` of sound
 * ahead of what it played (a write waits for room, like a blocking AudioTrack), plays
 * while started or after the end of the stream, and holds when paused. It records
 * what was still unplayed the moment it was paused.
 */
class RealTimeAudio : public IAudioRenderer {
 public:
  static constexpr int kBufferMs = 250;

  Status Open(int sampleRate, int) override {
    std::lock_guard<std::mutex> l(mu_);
    rate_ = sampleRate;
    return Status::Ok();
  }
  void Start() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    mode_ = Mode::Playing;
  }
  void Pause() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    if (mode_ != Mode::Paused) {
      unplayedAtPause_ = written_ - head_;
      ++pauses_;
    }
    mode_ = Mode::Paused;
  }
  void EndOfStream() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    if (mode_ == Mode::Playing) mode_ = Mode::Draining;
  }
  void Flush(uint64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    written_ = 0;
    head_ = 0;
    mode_ = Mode::Paused;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    const int64_t room = rate_ * kBufferMs / 1000 - (written_ - head_);
    if (room < frames) return 0;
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
  bool PlayedOut() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_ >= written_;
  }

  int64_t unplayedAtPause() {
    std::lock_guard<std::mutex> l(mu_);
    return unplayedAtPause_;
  }
  int pauses() {
    std::lock_guard<std::mutex> l(mu_);
    return pauses_;
  }
  int64_t written() {
    std::lock_guard<std::mutex> l(mu_);
    return written_;
  }

 private:
  enum class Mode { Paused, Playing, Draining };
  void Advance() {
    const int64_t now = NowNsHost();
    if (lastNs_ != 0 && mode_ != Mode::Paused) {
      carry_ += (now - lastNs_) * rate_;
      const int64_t frames = carry_ / 1'000'000'000LL;
      carry_ -= frames * 1'000'000'000LL;
      head_ = std::min(written_, head_ + frames);
    }
    lastNs_ = now;
  }
  std::mutex mu_;
  Mode mode_ = Mode::Paused;
  int rate_ = 48000;
  int64_t written_ = 0;
  int64_t head_ = 0;
  int64_t lastNs_ = 0;
  int64_t carry_ = 0;
  int64_t unplayedAtPause_ = -1;
  int pauses_ = 0;
};

}  // namespace

// The feeder is done well ahead of the output (it only waits for room), so at the end
// of the feed the output holds up to a quarter second of sound. A preview with no
// video renderer must not end (and pause the output) before that sound is played.
TEST(PreviewAudioEnd, NoVideoRendererPlaysTheBufferedSoundBeforeEnded) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto player = std::make_shared<PreviewPlayer>("vprev_audio_end", entry, opts);
  auto audio = std::make_unique<RealTimeAudio>();
  RealTimeAudio* out = audio.get();
  player->TakeAudioRenderer(std::move(audio));
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 0;
  seek.mode = SeekMode::Accurate;
  ASSERT_TRUE(player->Post(seek, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Play}, 0).status.ok);

  const int64_t deadline = NowNsHost() + 15'000'000'000LL;
  while (player->state().state != PreviewState::Ended && NowNsHost() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(player->state().state, PreviewState::Ended);
  // Ended pauses the output; every written frame was played by then.
  for (int i = 0; i < 100 && out->pauses() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GT(out->pauses(), 0);
  EXPECT_GT(out->written(), 0);
  EXPECT_EQ(out->unplayedAtPause(), 0)
      << "frames still buffered when the output was paused at the end";

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

namespace {

/** A picture that is over at once (a clip whose video is shorter than its sound). */
class EndedVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    if (display && !shown_) {
      shown_ = true;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override { shown_ = false; }
  void SignalEos(uint64_t gen) override {
    if (onEos) onEos(gen);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  bool shown_ = false;
};

}  // namespace

// The picture ended long before the sound: the clip ends with the sound, and that is
// when the output has played what it buffers, not when the feeder wrote the last of it.
TEST(PreviewAudioEnd, ShorterVideoWaitsForTheBufferedSoundBeforeEnded) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  auto player = std::make_shared<PreviewPlayer>("vprev_audio_end_video", entry, opts);
  auto audio = std::make_unique<RealTimeAudio>();
  RealTimeAudio* out = audio.get();
  player->TakeAudioRenderer(std::move(audio));
  player->TakeVideoRenderer(std::make_unique<EndedVideo>());
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  PreviewInput attached;
  attached.kind = PreviewInputKind::SurfaceAttached;
  player->Post(attached, 0);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 0;
  seek.mode = SeekMode::Accurate;
  ASSERT_TRUE(player->Post(seek, 0).status.ok);
  ASSERT_TRUE(player->Post({PreviewInputKind::Play}, 0).status.ok);

  const int64_t deadline = NowNsHost() + 15'000'000'000LL;
  while (player->state().state != PreviewState::Ended && NowNsHost() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(player->state().state, PreviewState::Ended);
  for (int i = 0; i < 100 && out->pauses() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GT(out->pauses(), 0);
  EXPECT_GT(out->written(), 0);
  EXPECT_EQ(out->unplayedAtPause(), 0)
      << "frames still buffered when the output was paused at the end";
  // The end position is the end of the clip, not a point before the sound's tail.
  EXPECT_GE(player->state().positionUs, 2'700'000);

  player->Post({PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}
