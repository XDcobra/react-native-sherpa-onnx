/**
 * Host tests for the spectrum visualization: the profile's duration and timeline frame spacing
 * are microseconds computed from the samples, and the sidecar keeps them (version 2).
 */
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "AudioVisualization.h"
#include "AudioVisualizationSidecar.h"

namespace {

std::vector<float> Sine(int frames, int rate) {
  std::vector<float> out(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    out[static_cast<size_t>(i)] = 0.5F * std::sin(2.0 * M_PI * 440.0 * i / rate);
  }
  return out;
}

}  // namespace

TEST(AudioVisualizationUnits, DurationAndFrameSpacingAreMicrosecondsFromSamples) {
  sherpa::AudioVisualizationConfig cfg;
  cfg.sampleRate = 16000;
  cfg.barCount = 16;
  cfg.timeline.enabled = true;
  cfg.timeline.frameDurationUs = 250000.0;
  sherpa::AudioVisualizationAccumulator acc(cfg);
  // 16001 frames at 16 kHz = 1 000 062.5 µs -> 1 000 062.
  const auto pcm = Sine(16001, 16000);
  acc.feed(pcm.data(), static_cast<int>(pcm.size()));
  const auto profile = acc.finish();
  EXPECT_EQ(profile.durationUs, 1000062);
  EXPECT_DOUBLE_EQ(profile.frameDurationUs, 250000.0);
  EXPECT_EQ(profile.frameCount, 5);  // ceil(1 000 062 / 250 000)
}

TEST(AudioVisualizationUnits, FrameDurationIsValidatedInMicroseconds) {
  sherpa::AudioVisualizationConfig cfg;
  cfg.sampleRate = 16000;
  cfg.timeline.enabled = true;
  cfg.timeline.frameDurationUs = 500.0;  // 0.5 ms: below the 50 000 µs floor
  EXPECT_THROW(sherpa::AudioVisualizationAccumulator acc(cfg), std::runtime_error);
  cfg.timeline.frameDurationUs = 50000.0;
  EXPECT_NO_THROW(sherpa::AudioVisualizationAccumulator acc(cfg));
}

TEST(AudioVisualizationUnits, SidecarKeepsMicrosecondsAndRejectsVersion1) {
  sherpa::AudioVisualizationProfile profile;
  profile.sampleRate = 16000;
  profile.durationUs = 10800000123;  // 3 h: beyond 32 bits
  profile.barCount = 4;
  profile.levels = {0.1F, 0.2F, 0.3F, 0.4F};
  profile.frameCount = 8;
  profile.frameDurationUs = 1350000015.375;
  profile.frames.assign(32, 0.5F);
  std::string err;
  auto bytes = sherpa::encodeAudioVisualizationSidecar(profile, {}, &err);
  ASSERT_FALSE(bytes.empty()) << err;
  sherpa::AudioVisualizationProfile back;
  ASSERT_TRUE(sherpa::decodeAudioVisualizationSidecar(bytes.data(), bytes.size(), true, &back, &err))
      << err;
  EXPECT_EQ(back.durationUs, 10800000123);
  EXPECT_DOUBLE_EQ(back.frameDurationUs, 1350000015.375);
  EXPECT_EQ(back.frameCount, 8);

  // A version-1 file stored milliseconds: rejected, also when not strict.
  bytes[4] = 1;
  bytes[5] = 0;
  EXPECT_FALSE(
      sherpa::decodeAudioVisualizationSidecar(bytes.data(), bytes.size(), false, &back, &err));
  EXPECT_NE(err.find("AUDIO_VISUALIZATION_SIDECAR_UNSUPPORTED"), std::string::npos) << err;
}
