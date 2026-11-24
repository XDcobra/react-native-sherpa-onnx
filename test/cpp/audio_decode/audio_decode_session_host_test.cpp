/**
 * Host tests for AudioDecodeSession: the reported output channel layout must match
 * the interleaved PCM actually delivered through onChunk (forceMono true/false).
 */
#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "AudioDecodeSession.h"

#ifdef __APPLE__
// NativeDiagnostic.cpp only ships no-op platform hooks for non-Apple hosts; the real macOS/iOS
// ones live in NativeDiagnosticIOS.mm (Objective-C++, not part of this host test).
namespace sherpa::diag {
void InstallPlatformSignalHandlers() {}
void DumpCrashLogFromBuffer(const char*, size_t) {}
void LogRecordTrail(const char*, const char*, const char*) {}
void OnCrashSignal(int) {}
}  // namespace sherpa::diag
#endif

namespace {

// Writes a PCM S16LE WAV with constant per-channel values so interleave order is checkable.
std::string WriteWav(const std::string& name, int sampleRate, int channels, int frames,
                     const std::vector<int16_t>& perChannel) {
  const std::string path = std::string(::testing::TempDir()) + name;
  std::ofstream out(path, std::ios::binary);
  const uint32_t dataBytes = static_cast<uint32_t>(frames) * channels * 2;
  auto w32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
  auto w16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
  out.write("RIFF", 4);
  w32(36 + dataBytes);
  out.write("WAVEfmt ", 8);
  w32(16);
  w16(1);
  w16(static_cast<uint16_t>(channels));
  w32(static_cast<uint32_t>(sampleRate));
  w32(static_cast<uint32_t>(sampleRate * channels * 2));
  w16(static_cast<uint16_t>(channels * 2));
  w16(16);
  out.write("data", 4);
  w32(dataBytes);
  for (int i = 0; i < frames; ++i) {
    for (int c = 0; c < channels; ++c) {
      const int16_t v = perChannel[c];
      out.write(reinterpret_cast<const char*>(&v), 2);
    }
  }
  return path;
}

struct Decoded {
  sherpa::AudioDecodeResult result;
  std::vector<float> samples;
};

Decoded Decode(const std::string& path, bool forceMono, int targetRate) {
  sherpa::AudioDecodeConfig cfg;
  cfg.forceMono = forceMono;
  cfg.targetSampleRate = targetRate;
  Decoded d;
  std::atomic<bool> cancel{false};
  d.result = sherpa::decodeFile(
      path.c_str(), cfg,
      [&](const float* s, int n) { d.samples.insert(d.samples.end(), s, s + n); }, nullptr,
      nullptr, cancel);
  return d;
}

}  // namespace

TEST(AudioDecodeChannels, StereoForceMonoFalseReportsTwoChannelsInterleaved) {
  const int frames = 4800;
  const std::string wav = WriteWav("dec_stereo_a.wav", 48000, 2, frames, {8192, -16384});
  const Decoded d = Decode(wav, /*forceMono=*/false, /*targetRate=*/0);
  std::remove(wav.c_str());
  EXPECT_EQ(d.result.sourceChannels, 2);
  EXPECT_EQ(d.result.outputChannels, 2);
  ASSERT_EQ(d.samples.size(), static_cast<size_t>(frames) * 2);
  // Interleaved L,R,L,R: check the middle (resampler/filters settled).
  const size_t mid = static_cast<size_t>(frames) / 2 * 2;
  EXPECT_NEAR(d.samples[mid], 0.25f, 0.01f);
  EXPECT_NEAR(d.samples[mid + 1], -0.5f, 0.01f);
}

TEST(AudioDecodeChannels, StereoForceMonoFalseWithResampleKeepsTwoChannels) {
  const int frames = 4800;  // 0.1 s at 48 kHz
  const std::string wav = WriteWav("dec_stereo_b.wav", 48000, 2, frames, {8192, -16384});
  const Decoded d = Decode(wav, /*forceMono=*/false, /*targetRate=*/16000);
  std::remove(wav.c_str());
  EXPECT_EQ(d.result.outputChannels, 2);
  EXPECT_EQ(d.samples.size() % 2, 0u);
  EXPECT_NEAR(static_cast<double>(d.samples.size() / 2), 1600.0, 32.0);
}

TEST(AudioDecodeChannels, StereoForceMonoTrueReportsOneChannel) {
  const int frames = 4800;
  const std::string wav = WriteWav("dec_stereo_c.wav", 48000, 2, frames, {8192, -16384});
  const Decoded d = Decode(wav, /*forceMono=*/true, /*targetRate=*/0);
  std::remove(wav.c_str());
  EXPECT_EQ(d.result.sourceChannels, 2);
  EXPECT_EQ(d.result.outputChannels, 1);
  ASSERT_EQ(d.samples.size(), static_cast<size_t>(frames));
  // swresample downmix is (L + R) * sqrt(1/2) here; only check it lies between the channels.
  EXPECT_LT(d.samples[frames / 2], -0.1f);
  EXPECT_GT(d.samples[frames / 2], -0.25f);
}

TEST(AudioDecodeChannels, MonoWavFastPathReportsOneChannel) {
  const int frames = 1600;
  const std::string wav = WriteWav("dec_mono.wav", 16000, 1, frames, {8192});
  const Decoded d = Decode(wav, /*forceMono=*/false, /*targetRate=*/0);
  std::remove(wav.c_str());
  EXPECT_EQ(d.result.outputChannels, 1);
  EXPECT_EQ(d.samples.size(), static_cast<size_t>(frames));
}
