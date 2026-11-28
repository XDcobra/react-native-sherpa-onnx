// The mixer's live output on Apple platforms: AVSampleBufferAudioRenderer and
// its synchronizer as the clock (the path the iOS bridge uses).

#import <AVFoundation/AVFoundation.h>

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "AudioRegistry.h"
#include "SampleBufferAudioRenderer.h"
#include "mix/AudioMixer.h"
#include "mix/MixPlayer.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::mix;
using sherpa_onnx::video::preview::SampleBufferAudioRenderer;
using sherpa_onnx::video::preview::SynchronizerClock;

namespace {

std::string Buffer(const std::vector<float>& samples) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 48000, 1, &json,
                                             &code, &msg));
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

template <typename F>
bool WaitFor(F f, int ms) {
  for (int i = 0; i < ms / 10; ++i) {
    if (f()) return true;
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
  }
  return f();
}

std::unique_ptr<MixPlayer> Player(const std::shared_ptr<AudioMixer>& m) {
  auto out = std::make_unique<SampleBufferAudioRenderer>();
  (void)out->Open(m->sampleRate(), m->channels());  // creates the synchronizer
  auto clock = std::make_unique<SynchronizerClock>(out->synchronizer());
  return std::make_unique<MixPlayer>(m, std::move(out), std::move(clock));
}

}  // namespace

TEST(AudioMixSampleBuffer, PlaysToTheEndOnTheSynchronizerClock) {
  const std::string id = Buffer(std::vector<float>(48000 * 4 / 10, 0.1f));  // 400 ms
  MixPlan p;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  p.clips = {c};
  auto m = AudioMixer::Create(p, "", nullptr);
  ASSERT_TRUE(m.ok()) << m.status.errorMessage;
  auto player = Player(m.value);
  ASSERT_TRUE(player->Open().ok);
  player->Play();
  ASSERT_TRUE(WaitFor([&] { return player->Stats().positionUs > 100000; }, 2000))
      << "the synchronizer clock runs: pos " << player->Stats().positionUs << " ahead "
      << player->Stats().aheadMs << " blocks " << player->Stats().blocks << " state "
      << player->Stats().state;
  ASSERT_TRUE(WaitFor([&] { return player->Stats().state == "ended"; }, 3000));
  const auto st = player->Stats();
  EXPECT_EQ(st.underruns, 0);
  EXPECT_EQ(st.positionUs, 400000);
  EXPECT_EQ(st.outputUnderruns, -1) << "the sample buffer renderer does not report one";
  player->Stop();
  m.value.reset();
  pa_release_buffer(id);
}

TEST(AudioMixSampleBuffer, SeekMovesTheClockAndPauseHoldsIt) {
  const std::string id = Buffer(std::vector<float>(48000 * 2, 0.1f));
  MixPlan p;
  Clip c;
  c.id = "a";
  c.source.ref = id;
  p.clips = {c};
  auto m = AudioMixer::Create(p, "", nullptr);
  ASSERT_TRUE(m.ok());
  auto player = Player(m.value);
  ASSERT_TRUE(player->Open().ok);
  player->Seek(1'500'000);
  player->Play();
  ASSERT_TRUE(WaitFor([&] { return player->Stats().positionUs > 1'550'000; }, 2000));
  EXPECT_LT(player->Stats().positionUs, 1'900'000) << "playing from the seek point";
  player->Pause();
  ASSERT_TRUE(WaitFor([&] { return player->Stats().state == "paused"; }, 1000));
  const int64_t held = player->Stats().positionUs;
  WaitFor([] { return false; }, 150);
  EXPECT_NEAR(static_cast<double>(player->Stats().positionUs), static_cast<double>(held), 15000.0);
  player->Play();
  ASSERT_TRUE(WaitFor([&] { return player->Stats().state == "ended"; }, 3000));
  EXPECT_EQ(player->Stats().underruns, 0);
  player->Stop();
  m.value.reset();
  pa_release_buffer(id);
}
