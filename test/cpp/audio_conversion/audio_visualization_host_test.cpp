/**
 * Host tests for the spectrum visualization: the profile's duration and timeline frame spacing
 * are microseconds computed from the samples, and the sidecar keeps them (version 1).
 */
#include <gtest/gtest.h>

#include <algorithm>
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

TEST(AudioVisualizationUnits, CountTimelineKeepsEarlyAndLatePeaksAcrossCompaction) {
  sherpa::AudioVisualizationConfig cfg;
  cfg.fftSize = 256;
  cfg.hopSize = 128;
  cfg.barCount = 16;
  cfg.timeline.enabled = true;
  cfg.timeline.frameCount = 8;
  const auto tone = Sine(2048, cfg.sampleRate);
  std::vector<float> pcm(131072, 0.0F);
  std::copy(tone.begin(), tone.end(), pcm.begin());
  std::copy(tone.begin(), tone.end(), pcm.end() - tone.size());

  sherpa::AudioVisualizationAccumulator streamed(cfg);
  for (size_t i = 0; i < pcm.size(); i += 1024) {
    streamed.feed(pcm.data() + i, 1024);
  }
  const auto profile = streamed.finish();
  const auto expected = sherpa::computeAudioVisualizationProfile(pcm.data(), pcm.size(), cfg);
  ASSERT_EQ(profile.frameCount, 8);
  ASSERT_EQ(profile.frames.size(), 128u);
  EXPECT_EQ(profile.frames, expected.frames);
  EXPECT_DOUBLE_EQ(profile.frameDurationUs, 1024000.0);
  EXPECT_GT(*std::max_element(profile.frames.begin(), profile.frames.begin() + 16), 0.0F);
  EXPECT_EQ(*std::max_element(profile.frames.begin() + 16, profile.frames.end() - 16), 0.0F);
  EXPECT_GT(*std::max_element(profile.frames.end() - 16, profile.frames.end()), 0.0F);
}

TEST(AudioVisualizationUnits, DurationTimelineCoversEntireStreamAfterCompaction) {
  sherpa::AudioVisualizationConfig cfg;
  cfg.fftSize = 256;
  cfg.hopSize = 128;
  cfg.barCount = 16;
  cfg.timeline.enabled = true;
  cfg.timeline.frameDurationUs = 50000.0;
  sherpa::AudioVisualizationAccumulator acc(cfg);
  const auto tone = Sine(1600, cfg.sampleRate);
  const std::vector<float> silence(tone.size(), 0.0F);
  // 102.4 s of audio, four times the nominal 512-frame span.
  for (int i = 0; i < 1024; ++i) {
    acc.feed((i == 0 || i == 1023 ? tone : silence).data(), 1600);
  }
  const auto profile = acc.finish();
  ASSERT_EQ(profile.frameCount, 512);
  EXPECT_DOUBLE_EQ(profile.frameDurationUs, 200000.0);
  ASSERT_EQ(profile.frames.size(), 512u * 16);
  EXPECT_GT(*std::max_element(profile.frames.begin(), profile.frames.begin() + 16), 0.0F);
  EXPECT_EQ(*std::max_element(profile.frames.begin() + 16, profile.frames.end() - 16), 0.0F);
  EXPECT_GT(*std::max_element(profile.frames.end() - 16, profile.frames.end()), 0.0F);
}

TEST(AudioVisualizationUnits, SidecarKeepsMicroseconds) {
  sherpa::AudioVisualizationProfile profile;
  profile.sampleRate = 16000;
  profile.durationUs = 10800000123;  // 3 h: beyond 32 bits
  profile.barCount = 4;
  profile.levels = {0.1F, 0.2F, 0.3F, 0.4F};
  profile.frameCount = 8;
  profile.frameDurationUs = 1350000015.375;
  profile.frames.assign(32, 0.5F);
  std::string err;
  std::string code;
  auto bytes = sherpa::encodeAudioVisualizationSidecar(profile, {}, &err, &code);
  ASSERT_FALSE(bytes.empty()) << err;
  sherpa::AudioVisualizationProfile back;
  ASSERT_TRUE(sherpa::decodeAudioVisualizationSidecar(bytes.data(), bytes.size(), true, &back, &err, &code))
      << err;
  EXPECT_EQ(back.durationUs, 10800000123);
  EXPECT_DOUBLE_EQ(back.frameDurationUs, 1350000015.375);
  EXPECT_EQ(back.frameCount, 8);

  // Any version other than 1 is rejected, strict or not.
  auto mutated = bytes;
  for (uint8_t v : {0, 2, 255}) {
    mutated[4] = v;
    mutated[5] = 0;
    EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(mutated.data(), mutated.size(), false, &back, &err, &code));
    EXPECT_EQ(code, "AUDIO_VISUALIZATION_SIDECAR_UNSUPPORTED") << err;
  }
}

TEST(AudioVisualizationSidecar, RejectsMalformedAndTruncatedFiles) {
  sherpa::AudioVisualizationProfile profile;
  profile.sampleRate = 16000;
  profile.durationUs = 1000000;
  profile.barCount = 4;
  profile.levels = {0.1F, 0.2F, 0.3F, 0.4F};
  profile.frameCount = 8;
  profile.frameDurationUs = 100000.0;
  profile.frames.assign(32, 0.5F);
  std::string err;
  std::string code;
  const auto bytes = sherpa::encodeAudioVisualizationSidecar(profile, {}, &err, &code);
  ASSERT_FALSE(bytes.empty()) << err;
  sherpa::AudioVisualizationProfile back;

  // Every strict prefix is rejected cleanly (no crash, no out-of-bounds read).
  for (size_t n = 0; n < bytes.size(); ++n) {
    for (bool strict : {true, false}) {
      EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(bytes.data(), n, strict, &back, &err, &code))
          << "prefix " << n;
      EXPECT_EQ(code.rfind("AUDIO_VISUALIZATION_", 0), 0u) << code << ": " << err;
    }
  }
  EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(nullptr, 100, true, &back, &err, &code));

  // Bad magic.
  auto bad = bytes;
  bad[0] = 'X';
  EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(bad.data(), bad.size(), true, &back, &err, &code));
  EXPECT_EQ(code, "AUDIO_VISUALIZATION_SIDECAR_INVALID") << err;

  // Implausible counts: bar count 0 and a huge frame count claim more data than the file holds.
  bad = bytes;
  bad[12] = bad[13] = bad[14] = bad[15] = 0;  // barCount at offset 12
  EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(bad.data(), bad.size(), true, &back, &err, &code));
  bad = bytes;
  bad[12] = 0xff;
  bad[13] = 0xff;
  bad[14] = 0xff;
  bad[15] = 0x7f;
  EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(bad.data(), bad.size(), true, &back, &err, &code));

  // Non-finite duration (NaN at offset 20) is rejected instead of converted.
  bad = bytes;
  for (int i = 0; i < 6; ++i) bad[20 + i] = 0;
  bad[26] = 0xf8;
  bad[27] = 0x7f;
  EXPECT_FALSE(sherpa::decodeAudioVisualizationSidecar(bad.data(), bad.size(), true, &back, &err, &code));
  EXPECT_EQ(code, "AUDIO_VISUALIZATION_SIDECAR_INVALID") << err;
}
