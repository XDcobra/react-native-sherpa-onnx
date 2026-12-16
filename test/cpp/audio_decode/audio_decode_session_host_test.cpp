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

#include <fcntl.h>
#include <unistd.h>

#include "AudioDecodeSession.h"
#include "audiobuffer/WavHeader.h"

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
  int channels = 1;  // the chunk count is frames: n * channels interleaved floats
  d.result = sherpa::decodeFile(
      path.c_str(), cfg,
      [&](const float* s, int n) {
        d.samples.insert(d.samples.end(), s, s + static_cast<size_t>(n) * channels);
      },
      nullptr, [&](int, int sourceChannels) { channels = forceMono ? 1 : sourceChannels; },
      cancel);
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

TEST(AudioDecodeChannels, FloatWavWithOddFormatChunkAndEmptyData) {
  const std::string path = std::string(::testing::TempDir()) + "dec_odd_float.wav";
  for (int frames : {0, 1}) {
    // fmt has one extension byte plus its RIFF pad. JUNK also has a pad.
    const char header[] =
        "RIFF\x30\0\0\0WAVEJUNK\x01\0\0\0x\0fmt \x11\0\0\0"
        "\x03\0\x01\0\x80\x3e\0\0\0\xfa\0\0\x04\0\x20\0x\0data";
    const uint32_t dataSize = frames * sizeof(float);
    const float sample = 0.25f;
    {
      std::ofstream out(path, std::ios::binary);
      out.write(header, sizeof(header) - 1);
      out.write(reinterpret_cast<const char *>(&dataSize), sizeof(dataSize));
      if (frames) out.write(reinterpret_cast<const char *>(&sample), sizeof(sample));
      const char riffSize = static_cast<char>(out.tellp() - std::streamoff(8));
      out.seekp(4);
      out.put(riffSize);
    }
    const auto probe = sherpa::probeFileDuration(path.c_str());
    EXPECT_TRUE(probe.isExact);
    EXPECT_EQ(probe.durationUs, frames * 62);
    const auto decoded = Decode(path, true, 0);
    EXPECT_EQ(decoded.result.sourceSampleRate, 16000);
    ASSERT_EQ(decoded.samples.size(), static_cast<size_t>(frames));
    if (frames) EXPECT_EQ(decoded.samples.front(), sample);
  }
  std::remove(path.c_str());
}

TEST(AudioDecodeChannels, WavWithTruncatedOrStreamingDataKeepsCompleteFrames) {
  const auto path = WriteWav("dec_truncated.wav", 16000, 1, 2, {8192});
  {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out.put('\x7F');  // Incomplete PCM16 frame after two valid frames.
  }
  for (uint32_t declared : {5u, 8u, UINT32_MAX}) {
    SCOPED_TRACE(declared);
    {
      std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
      ASSERT_TRUE(file.seekp(40));
      for (int shift = 0; shift < 32; shift += 8) {
        file.put(static_cast<char>((declared >> shift) & 0xff));
      }
      ASSERT_TRUE(file);
    }
    FILE* file = std::fopen(path.c_str(), "rb");
    ASSERT_NE(file, nullptr);
    const auto header = so::ParseWavHeader(file);
    EXPECT_EQ(ftello(file), header.dataOffset);
    std::fclose(file);
    ASSERT_TRUE(header.valid);
    EXPECT_EQ(header.dataSize, 4);
    const auto probe = sherpa::probeFileDuration(path.c_str());
    EXPECT_TRUE(probe.isExact);
    EXPECT_EQ(probe.durationUs, 125);
    EXPECT_EQ(Decode(path, true, 0).samples, (std::vector<float>{0.25f, 0.25f}));
  }
  std::remove(path.c_str());
}

// The chunk callback's count is frames (one sample per channel), as documented:
// a stereo chunk of N frames points at N * 2 interleaved floats.
namespace {

struct FrameCounts {
  sherpa::AudioDecodeResult result;
  std::vector<int> chunkFrames;
  std::vector<float> samples;  // N * channels floats per chunk, as the contract says
  int64_t lastProgressFrames = 0;
};

FrameCounts DecodeCountingFrames(const std::string& path, int targetRate, int chunkSize) {
  sherpa::AudioDecodeConfig cfg;
  cfg.forceMono = false;
  cfg.targetSampleRate = targetRate;
  cfg.chunkSize = chunkSize;
  FrameCounts out;
  int channels = 1;
  std::atomic<bool> cancel{false};
  out.result = sherpa::decodeFile(
      path.c_str(), cfg,
      [&](const float* s, int frames) {
        out.chunkFrames.push_back(frames);
        out.samples.insert(out.samples.end(), s, s + static_cast<size_t>(frames) * channels);
      },
      [&](int64_t framesDecoded, int64_t, int) { out.lastProgressFrames = framesDecoded; },
      [&](int, int sourceChannels) { channels = sourceChannels; }, cancel);
  return out;
}

}  // namespace

TEST(AudioDecodeChunkFrames, StereoChunkCountIsFramesNotInterleavedSamples) {
  const int frames = 4800;
  const std::string wav = WriteWav("dec_frames_a.wav", 48000, 2, frames, {8192, -16384});
  const FrameCounts d = DecodeCountingFrames(wav, /*targetRate=*/0, /*chunkSize=*/1000);
  std::remove(wav.c_str());
  ASSERT_EQ(d.result.outputChannels, 2);
  int64_t total = 0;
  for (int n : d.chunkFrames) {
    EXPECT_LE(n, 1000) << "chunkSize is frames per callback";
    total += n;
  }
  EXPECT_EQ(total, frames);
  EXPECT_EQ(d.result.totalFramesDecoded, frames);
  EXPECT_EQ(d.lastProgressFrames, frames);
  ASSERT_EQ(d.samples.size(), static_cast<size_t>(frames) * 2);
  // The whole delivered stream is interleaved L, R pairs (middle: filters settled).
  const size_t mid = static_cast<size_t>(frames) / 2 * 2;
  EXPECT_NEAR(d.samples[mid], 0.25f, 0.01f);
  EXPECT_NEAR(d.samples[mid + 1], -0.5f, 0.01f);
}

TEST(AudioDecodeChunkFrames, StereoResampledChunkCountIsFrames) {
  const int frames = 4800;  // 0.1 s at 48 kHz -> about 1600 frames at 16 kHz
  const std::string wav = WriteWav("dec_frames_b.wav", 48000, 2, frames, {8192, -16384});
  const FrameCounts d = DecodeCountingFrames(wav, /*targetRate=*/16000, /*chunkSize=*/512);
  std::remove(wav.c_str());
  int64_t total = 0;
  for (int n : d.chunkFrames) {
    EXPECT_LE(n, 512);
    total += n;
  }
  EXPECT_NEAR(static_cast<double>(total), 1600.0, 32.0);
  EXPECT_EQ(d.result.totalFramesDecoded, total);
  EXPECT_EQ(d.samples.size(), static_cast<size_t>(total) * 2);
}

// The probe reports microseconds computed from the WAV frames (not whole milliseconds).
TEST(AudioProbeDuration, WavDurationIsMicrosecondsFromFrames) {
  // 16001 frames at 16 kHz = 1 000 062.5 us -> 1 000 062 (floor); stereo counts frames.
  const std::string path = WriteWav("probe_16001.wav", 16000, 2, 16001, {100, -100});
  const auto probe = sherpa::probeFileDuration(path.c_str());
  EXPECT_TRUE(probe.isExact);
  EXPECT_EQ(probe.durationUs, 1000062);
  std::remove(path.c_str());
}

// Audio file decode drops the encoder priming the MP4 declares (libavcodec
// honours the skip-samples side data libavformat puts on the first packet, in
// FFmpeg 8 too): the click the fixtures have at media time 0 is the first sound.
TEST(AudioDecodePriming, AnMp4EditListPrimingIsNotDecodedAsSound) {
  const std::string dir = std::string(__FILE__).substr(0, std::string(__FILE__).rfind('/'));
  for (const char* f : {"av_clicks_aac.mp4", "av_clicks_aac_at.mp4"}) {
    const std::string path = dir + "/../../fixtures/videobuffer/" + f;
    if (!std::ifstream(path).good()) continue;
    const Decoded d = Decode(path, /*forceMono=*/true, /*targetRate=*/0);
    ASSERT_EQ(d.result.sourceSampleRate, 48000) << f;
    size_t i = 0;
    while (i < d.samples.size() && std::fabs(d.samples[i]) < 0.3f) ++i;
    ASSERT_LT(i, d.samples.size()) << f;
    EXPECT_LT(static_cast<double>(i) * 1e6 / 48000, 2500.0) << f << " the click at 0 is first";
    // 3 s of declared audio; FFmpeg 8 also delivers the encoder's end padding
    // of the last packet (up to one frame), FFmpeg 9 cuts it.
    EXPECT_GE(d.samples.size(), 144000u) << f;
    EXPECT_LT(d.samples.size(), 144000u + 2048u) << f;
  }
}

// The same through a file descriptor (an Android content:// URI), where the
// decoder rewinds an MP4 by a stream seek: it must start at the stream's first
// packet, which carries the priming, not at the packet at 0. Started at 0, the
// first frame decoded without the packet before it and the click at 0 was lost.
TEST(AudioDecodePriming, AFileDescriptorDecodeKeepsThePrimingPacket) {
  const std::string dir = std::string(__FILE__).substr(0, std::string(__FILE__).rfind('/'));
  for (const char* f : {"av_clicks_aac.mp4", "av_clicks_aac_at.mp4", "av_clicks_mp3.mp4",
                        "av_clicks_aac_frag.mp4"}) {
    const std::string path = dir + "/../../fixtures/videobuffer/" + f;
    if (!std::ifstream(path).good()) continue;
    const Decoded byPath = Decode(path, /*forceMono=*/true, /*targetRate=*/0);
    const int fd = open(path.c_str(), O_RDONLY);
    ASSERT_GE(fd, 0) << f;
    sherpa::AudioDecodeConfig cfg;
    cfg.forceMono = true;
    cfg.targetSampleRate = 0;
    std::vector<float> samples;
    std::atomic<bool> cancel{false};
    sherpa::decodeFile(
        path.c_str(), fd, cfg,
        [&](const float* s, int n) { samples.insert(samples.end(), s, s + n); }, nullptr,
        nullptr, cancel);
    close(fd);
    size_t i = 0;
    while (i < samples.size() && std::fabs(samples[i]) < 0.3f) ++i;
    ASSERT_LT(i, samples.size()) << f;
    EXPECT_LT(static_cast<double>(i) * 1e6 / 48000, 2500.0) << f << " the click at 0 is first";
    EXPECT_EQ(samples.size(), byPath.samples.size()) << f;
  }
}
