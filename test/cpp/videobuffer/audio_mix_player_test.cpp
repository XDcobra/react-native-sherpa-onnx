// Live mixer output (MixPlayer) against a simulated audio device, and the
// JSON bridge the platform modules call.

#include "AudioRegistry.h"
#include "mix/AudioMixer.h"
#include "mix/MixBridge.h"
#include "mix/MixPlayer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::mix;

namespace {

constexpr int kRate = 48000;

std::string Buffer(const std::vector<float>& samples, int channels = 1) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), kRate,
                                             channels, &json, &code, &msg));
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

std::vector<float> RampSamples(int64_t frames) {
  std::vector<float> v(static_cast<size_t>(frames));
  for (int64_t i = 0; i < frames; ++i) v[static_cast<size_t>(i)] = static_cast<float>(i % 997) / 997.f;
  return v;
}

/**
 * A device that plays in real time: the head advances with the clock while
 * started, never past what was written. Holds 50 ms; `stallUntil` refuses
 * writes for a while (a late render thread).
 */
class FakeOutput : public preview::IAudioRenderer {
 public:
  Status Open(int rate, int channels) override {
    rate_ = rate;
    channels_ = channels;
    return Status::Ok();
  }
  void Start() override {
    std::lock_guard<std::mutex> l(mu_);
    if (!running_) {
      running_ = true;
      t0_ = Now();
      base_ = head_;
    }
  }
  void Pause() override {
    std::lock_guard<std::mutex> l(mu_);
    head_ = HeadLocked();
    running_ = false;
  }
  void Flush(uint64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    head_ = 0;
    written_ = 0;
    base_ = 0;
    running_ = false;
    ++flushes;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float* data, int frames, int64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    if (Now() < stallUntilMs.load()) return 0;
    const int64_t room = rate_ * holdMs / 1000 - (written_ - HeadLocked());
    const int n = static_cast<int>(std::min<int64_t>(frames, std::max<int64_t>(room, 0)));
    captured.insert(captured.end(), data, data + static_cast<size_t>(n) * channels_);
    written_ += n;
    return n;
  }
  void Close() override {}
  int64_t HeadPosition() override {
    std::lock_guard<std::mutex> l(mu_);
    return HeadLocked();
  }
  int64_t FramesWritten() override { return written_; }
  size_t CapturedSize() {
    std::lock_guard<std::mutex> l(mu_);
    return captured.size();
  }

  std::vector<float> captured;
  std::atomic<double> stallUntilMs{0};
  int flushes = 0;
  /** What the device holds ahead of its head. */
  int holdMs = 50;

  static double Now() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
  }

 private:
  int64_t HeadLocked() const {
    if (!running_) return head_;
    const int64_t played = base_ + static_cast<int64_t>((Now() - t0_) * rate_ / 1000.0);
    return std::min(played, written_);
  }
  mutable std::mutex mu_;
  int rate_ = kRate;
  int channels_ = 1;
  bool running_ = false;
  double t0_ = 0;
  int64_t base_ = 0;
  int64_t head_ = 0;
  int64_t written_ = 0;
};

std::shared_ptr<AudioMixer> Mixer(const std::string& id, int64_t frames, double gain = 1.0) {
  MixPlan p;
  p.channels = 1;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  c.sourceOutUs = frames * 1000000 / kRate;
  c.gain = gain;
  p.clips = {c};
  auto m = AudioMixer::Create(p, "", nullptr);
  EXPECT_TRUE(m.ok()) << m.status.errorMessage;
  return m.value;
}

/** The first write stays inside the device for a while (a render thread busy in the output). */
class SlowFirstWriteOutput : public FakeOutput {
 public:
  int Write(const float* data, int frames, int64_t ptsUs) override {
    if (!entered.exchange(true)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    return FakeOutput::Write(data, frames, ptsUs);
  }
  std::atomic<bool> entered{false};
};

template <typename F>
bool WaitFor(F f, int ms) {
  for (int i = 0; i < ms / 5; ++i) {
    if (f()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return f();
}

}  // namespace

TEST(AudioMixPlayer, PlaysTheMixToTheEndSampleForSample) {
  const std::string id = Buffer(RampSamples(kRate * 3 / 10));  // 300 ms
  auto mixer = Mixer(id, kRate * 3 / 10);
  std::vector<float> ref(static_cast<size_t>(kRate * 3 / 10));
  RenderMix(*mixer->plan(), 0, static_cast<int>(ref.size()), ref.data());
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  const auto st = player.Stats();
  EXPECT_EQ(st.underruns, 0);
  EXPECT_EQ(st.positionUs, 300000);
  const size_t once = out->CapturedSize();
  // The mix, then silence the output played until it was paused at the end.
  ASSERT_GE(once, ref.size());
  EXPECT_TRUE(std::equal(ref.begin(), ref.end(), out->captured.begin()));
  EXPECT_TRUE(std::all_of(out->captured.begin() + static_cast<long>(ref.size()),
                          out->captured.begin() + static_cast<long>(once),
                          [](float v) { return v == 0.f; }));

  // Play after the end starts over and plays the whole mix again.
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return out->CapturedSize() > once + ref.size(); }, 3000))
      << "the second play rendered the mix";
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  EXPECT_EQ(player.Stats().positionUs, 300000);
  player.Stop();
  EXPECT_TRUE(std::equal(ref.begin(), ref.end(),
                         out->captured.begin() + static_cast<long>(once)));
  pa_release_buffer(id);
}

TEST(AudioMixPlayer, CountsAnUnderrunWhenTheMixIsLate) {
  const std::string id = Buffer(RampSamples(kRate));
  auto mixer = Mixer(id, kRate);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 200000; }, 2000));
  EXPECT_EQ(player.Stats().underruns, 0);
  out->stallUntilMs = FakeOutput::Now() + 200;  // the device drains its 50 ms
  ASSERT_TRUE(WaitFor([&] { return player.Stats().underruns >= 1; }, 1500));
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  EXPECT_EQ(player.Stats().underruns, 1) << "one dry spell, counted once";
  player.Stop();
  pa_release_buffer(id);
}

TEST(AudioMixPlayer, SeekPlaysFromTheFrameSought) {
  const std::string id = Buffer(RampSamples(kRate / 2));  // 500 ms
  auto mixer = Mixer(id, kRate / 2);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Seek(250'000);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  player.Stop();
  std::vector<float> ref(static_cast<size_t>(kRate / 2));
  RenderMix(*mixer->plan(), 0, static_cast<int>(ref.size()), ref.data());
  ASSERT_GE(out->captured.size(), ref.size() / 2);
  EXPECT_TRUE(std::equal(ref.begin() + kRate / 4, ref.end(), out->captured.begin()));
  pa_release_buffer(id);
}

TEST(AudioMixPlayer, SeekAndLivePlanChangeWithoutRestart) {
  const std::string id = Buffer(std::vector<float>(kRate * 2, 0.5f));
  auto mixer = Mixer(id, kRate * 2);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Seek(1'000'000);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 1'100'000; }, 2000));
  EXPECT_LT(player.Stats().positionUs, 1'400'000) << "playing from the seek point";
  // Halve the gain while playing: the output follows within the look-ahead.
  MixPlan p;
  p.channels = 1;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  c.gain = 0.5;
  p.clips = {c};
  const size_t before = out->CapturedSize();
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 4000));
  EXPECT_EQ(out->flushes, 1) << "only the seek flushed the output";
  EXPECT_FLOAT_EQ(out->captured[before > 0 ? before - 1 : 0], 0.5f);
  EXPECT_FLOAT_EQ(out->captured[out->captured.size() - static_cast<size_t>(
                      std::count(out->captured.begin(), out->captured.end(), 0.f)) - 1],
                  0.25f)
      << "the last sample of the mix is at the new gain";
  // The swap is a ramp: no step bigger than the 10 ms crossfade allows.
  const size_t mixed = out->captured.size() - static_cast<size_t>(std::count(
                                                  out->captured.begin(), out->captured.end(), 0.f));
  for (size_t i = 1; i < mixed; ++i) {
    ASSERT_LT(std::fabs(out->captured[i] - out->captured[i - 1]), 0.25f / 480 + 1e-6f) << i;
  }
  EXPECT_EQ(player.Stats().planSwaps, 2u);
  player.Stop();
  pa_release_buffer(id);
}

// After the end only `play` starts again: a volume change or a seek leaves the
// player stopped (a seek moves its position).
TEST(AudioMixPlayer, OnlyPlayStartsAgainAfterTheEnd) {
  const std::string id = Buffer(RampSamples(kRate * 3 / 10));  // 300 ms
  auto mixer = Mixer(id, kRate * 3 / 10);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  const size_t atEnd = out->CapturedSize();
  player.SetVolume(0.5f);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(player.Stats().state, "ended") << "a volume change restarted the play";
  EXPECT_EQ(player.Stats().positionUs, 300000);
  EXPECT_EQ(out->CapturedSize(), atEnd);
  player.Seek(100'000);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(player.Stats().state, "paused") << "a seek after the end started the play";
  EXPECT_EQ(player.Stats().positionUs, 100000);
  EXPECT_EQ(out->CapturedSize(), atEnd);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  EXPECT_GE(out->CapturedSize(), atEnd + static_cast<size_t>(kRate / 5))
      << "play from the seek point to the end";
  player.Stop();
  pa_release_buffer(id);
}

// `play` on a playing mix and `pause` on a paused or ended one change nothing:
// no restart, no flush, the position stays where it was.
TEST(AudioMixPlayer, PlayWhilePlayingAndPauseWhilePausedChangeNothing) {
  const std::string id = Buffer(RampSamples(kRate / 2));  // 500 ms
  auto mixer = Mixer(id, kRate / 2);
  std::vector<float> ref(static_cast<size_t>(kRate / 2));
  RenderMix(*mixer->plan(), 0, static_cast<int>(ref.size()), ref.data());
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 100000; }, 2000));
  const int flushes = out->flushes;
  const int64_t before = player.Stats().positionUs;
  player.Play();
  player.Play();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(player.Stats().state, "playing");
  EXPECT_GT(player.Stats().positionUs, before) << "a second play restarted the mix";
  EXPECT_EQ(out->flushes, flushes);

  player.Pause();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "paused"; }, 1000));
  const int64_t at = player.Stats().positionUs;
  player.Pause();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(player.Stats().state, "paused");
  EXPECT_EQ(player.Stats().positionUs, at);
  EXPECT_EQ(out->flushes, flushes);

  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  const size_t atEnd = out->CapturedSize();
  player.Pause();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(player.Stats().state, "ended") << "a pause after the end changed the state";
  EXPECT_EQ(player.Stats().positionUs, 500000);
  EXPECT_EQ(out->CapturedSize(), atEnd);
  player.Stop();
  // The mix went out once, in order: neither the second play nor the second
  // pause started it over.
  ASSERT_GE(out->captured.size(), ref.size());
  EXPECT_TRUE(std::equal(ref.begin(), ref.end(), out->captured.begin()));
  EXPECT_EQ(out->flushes, flushes);
  pa_release_buffer(id);
}

// A longer plan published while the output already holds the end's silence:
// the player plays on to the new end instead of stopping at the old one.
TEST(AudioMixPlayer, ALongerPlanNearTheEndPlaysOnToTheNewEnd) {
  const std::string id = Buffer(std::vector<float>(kRate, 0.5f));  // 1 s
  auto mixer = Mixer(id, kRate * 3 / 10);                            // plays 300 ms of it
  auto* out = new FakeOutput();
  out->holdMs = 500;  // the player's 200 ms look-ahead decides what is written
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  // Within the last 200 ms everything up to the end is written.
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 150'000; }, 2000));
  ASSERT_NE(player.Stats().state, "ended");
  MixPlan p;
  p.channels = 1;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  c.sourceOutUs = 600'000;
  p.clips = {c};
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 4000));
  const auto st = player.Stats();
  EXPECT_EQ(st.durationUs, 600000);
  EXPECT_EQ(st.positionUs, 600000) << "stopped at the old end";
  EXPECT_EQ(st.underruns, 0);
  EXPECT_EQ(player.Stats().planSwaps, 2u);
  player.Stop();
  pa_release_buffer(id);
}

TEST(AudioMixBridge, JsonCallsCoverTheMixerLifecycle) {
  const std::string id = Buffer(std::vector<float>(kRate, 0.5f));
  MixPlan p;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  c.sourceOutUs = 500'000;
  p.clips = {c};
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(p, &nums, &strs);
  const std::string created = bridge::Create(nums, strs, "");
  ASSERT_EQ(created.find("errorCode"), std::string::npos) << created;
  const auto at = created.find("mix_");
  const std::string mid = created.substr(at, created.find('"', at) - at);
  EXPECT_NE(created.find("\"channels\":2"), std::string::npos);
  EXPECT_NE(created.find("\"durationUs\":500000"), std::string::npos);
  const std::string levels = bridge::Measure(mid, {0, 500'000});
  // Mono 0.5 centred: 0.5·cos(π/4) on each channel.
  EXPECT_NE(levels.find("0.353553"), std::string::npos) << levels;
  const std::string status = bridge::StatusJson(mid);
  EXPECT_NE(status.find("\"state\":\"idle\""), std::string::npos) << status;
  EXPECT_NE(status.find("\"ramBytes\":0"), std::string::npos) << status;
  const std::string rendered = bridge::RenderToBuffer(mid, 0, -1, "");
  ASSERT_EQ(rendered.find("errorCode"), std::string::npos) << rendered;
  EXPECT_NE(bridge::Command(mid, "play", 0).find("AUDIO_MIX_OUTPUT_FAILED"),
            std::string::npos)
      << "no output opened";
  EXPECT_NE(bridge::Update(mid, {1}, {}).find("AUDIO_MIX_INVALID_PLAN"), std::string::npos);
  EXPECT_NE(bridge::AttachPreview(mid, "vprev_missing").find("VIDEO_PREVIEW_NOT_FOUND"),
            std::string::npos);
  bridge::Release(mid);
  EXPECT_NE(bridge::StatusJson(mid).find("AUDIO_MIX_NOT_FOUND"), std::string::npos);
  EXPECT_EQ(bridge::ErrorJson("X", "a \"q\"\n"),
            R"({"errorCode":"X","message":"a \"q\"\u000a"})");
  pa_release_buffer(id);
}

// A mixer that never played is not playing: `pause` resolves with its status
// and changes nothing, as on a paused one. Seek and volume still need the
// output the first `play` opens.
TEST(AudioMixBridge, PauseBeforeTheFirstPlayChangesNothing) {
  const std::string id = Buffer(std::vector<float>(kRate, 0.5f));
  MixPlan p;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  c.sourceOutUs = 500'000;
  p.clips = {c};
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(p, &nums, &strs);
  const std::string created = bridge::Create(nums, strs, "");
  ASSERT_EQ(created.find("errorCode"), std::string::npos) << created;
  const auto at = created.find("mix_");
  const std::string mid = created.substr(at, created.find('"', at) - at);
  for (int i = 0; i < 2; ++i) {
    const std::string paused = bridge::Command(mid, "pause", 0);
    EXPECT_EQ(paused.find("errorCode"), std::string::npos) << paused;
    EXPECT_NE(paused.find("\"state\":\"idle\""), std::string::npos) << paused;
    EXPECT_NE(paused.find("\"positionUs\":0"), std::string::npos) << paused;
  }
  EXPECT_FALSE(bridge::HasPlayer(mid)) << "pause opened no output";
  EXPECT_NE(bridge::Command(mid, "seek", 100'000).find("AUDIO_MIX_OUTPUT_FAILED"),
            std::string::npos);
  EXPECT_NE(bridge::Command(mid, "volume", 0.5).find("AUDIO_MIX_OUTPUT_FAILED"),
            std::string::npos);
  bridge::Release(mid);
  EXPECT_NE(bridge::Command(mid, "pause", 0).find("AUDIO_MIX_NOT_FOUND"), std::string::npos);
  pa_release_buffer(id);
}

// The render thread must never own the last reference of its mixer: the mixer's
// destructor stops the player and joins the render thread, which then joins
// itself (the release racing the first play).
TEST(AudioMixPlayer, ReleasingTheMixerWhileTheRenderThreadWritesDoesNotJoinItself) {
  const std::string id = Buffer(RampSamples(kRate));
  auto mixer = Mixer(id, kRate);
  std::weak_ptr<AudioMixer> watch = mixer;
  auto* out = new SlowFirstWriteOutput();
  auto player = std::make_shared<MixPlayer>(mixer, std::unique_ptr<preview::IAudioRenderer>(out),
                                            nullptr);
  ASSERT_TRUE(player->Open().ok);
  mixer->SetPlayer(player);
  player->Play();
  ASSERT_TRUE(WaitFor([&] { return out->entered.load(); }, 2000));
  mixer.reset();  // the registry's / the command's reference, dropped mid-write
  EXPECT_TRUE(WaitFor([&] { return watch.expired(); }, 2000));
  EXPECT_EQ(player->Stats().state == "playing" || player->Stats().state == "paused" ||
                player->Stats().state == "ended",
            true);
}

// iOS suspends an app without the `audio` background mode: a playing mix holds
// in the background and, when the app is back, is fed again from where it held
// (the output flushed first, so it starts with one rate change) and plays on.
// Setting the rate alone left the output stopped after a suspension.
TEST(AudioMixPlayer, TheBackgroundHoldsAndTheReturnFeedsAgainFromThePosition) {
  const std::string id = Buffer(RampSamples(kRate));  // 1 s
  auto mixer = Mixer(id, kRate);
  std::vector<float> ref(static_cast<size_t>(kRate));
  RenderMix(*mixer->plan(), 0, static_cast<int>(ref.size()), ref.data());
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 200000; }, 2000));
  player.AppBackground();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "paused"; }, 1000));
  const int64_t heldUs = player.Stats().positionUs;
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(player.Stats().positionUs, heldUs) << "held in the background";
  const int flushes = out->flushes;
  const size_t before = out->CapturedSize();
  EXPECT_GT(before, static_cast<size_t>(FramesAt(heldUs, kRate)))
      << "the output held sound past the position";

  player.AppForeground();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000))
      << "plays on when the app is back";
  player.Stop();
  EXPECT_EQ(out->flushes, flushes + 1) << "fed again after a flush";
  // From the frame it held at, to the end, once.
  const int64_t held = FramesAt(heldUs, kRate);
  bool found = false;
  for (int64_t at = std::max<int64_t>(0, held - 2); at <= held + 2 && !found; ++at) {
    const size_t n = ref.size() - static_cast<size_t>(at);
    found = out->captured.size() >= before + n &&
            std::equal(ref.begin() + at, ref.end(),
                       out->captured.begin() + static_cast<long>(before));
  }
  EXPECT_TRUE(found) << "the sound after the return starts where it held (" << held << ")";
  pa_release_buffer(id);
}

// A pause of its own in the background stays a pause; a mix that played on in
// the background and still runs is not fed again (that would cut its sound).
TEST(AudioMixPlayer, TheReturnLeavesAPausedMixPausedAndARunningOneAlone) {
  const std::string id = Buffer(RampSamples(kRate));
  auto mixer = Mixer(id, kRate);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 100000; }, 2000));
  const int flushes = out->flushes;
  player.AppForeground();  // not held: it played on
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(player.Stats().state, "playing");
  EXPECT_EQ(out->flushes, flushes);

  player.AppBackground();
  player.Pause();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "paused"; }, 1000));
  player.AppForeground();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(player.Stats().state, "paused") << "the app's own pause stays";
  EXPECT_EQ(out->flushes, flushes) << "a paused output starts as it is";
  player.Stop();
  pa_release_buffer(id);
}

// The platform dropped what the output held (iOS: the renderer flushed
// itself): the render thread feeds it again from the position and plays on.
TEST(AudioMixPlayer, AnOutputResetFeedsTheOutputAgain) {
  const std::string id = Buffer(RampSamples(kRate / 2));
  auto mixer = Mixer(id, kRate / 2);
  auto* out = new FakeOutput();
  MixPlayer player(mixer, std::unique_ptr<preview::IAudioRenderer>(out), nullptr);
  ASSERT_TRUE(player.Open().ok);
  player.Play();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().positionUs > 100000; }, 2000));
  const int flushes = out->flushes;
  ASSERT_TRUE(out->onOutputReset);
  out->onOutputReset();
  ASSERT_TRUE(WaitFor([&] { return player.Stats().state == "ended"; }, 3000));
  EXPECT_EQ(out->flushes, flushes + 1);
  EXPECT_EQ(player.Stats().positionUs, 500000);
  player.Stop();
  pa_release_buffer(id);
}
