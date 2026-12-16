#pragma once

#include <cstdint>
#include <cstdio>
#include <iosfwd>
#include <optional>

namespace so {

struct WavHeader {
  int sampleRate = 0;
  int channels = 0;
  int bitsPerSample = 0;
  uint16_t audioFormat = 0;
  int64_t dataOffset = 0;
  int64_t dataSize = 0;
  bool valid = false;
};

inline constexpr int64_t kWavHeaderSize = 44;

// On success the file is positioned at the data chunk, which may be empty.
// Regular files expose only complete data blocks present in the file.
WavHeader ParseWavHeader(FILE *file);

// Write a valid empty WAV as the placeholder, then seal sizes after writing PCM.
bool WriteWavHeader(FILE *file, int rate, int channels, int bits, uint16_t format);
bool WriteWavHeader(std::ostream &file, int rate, int channels, int bits, uint16_t format);
// Clamp to the largest complete block the RIFF header can describe. Invalid byte
// counts and alignments return nullopt. The writers support even-sized PCM blocks.
std::optional<uint32_t> WavDataSizeForHeader(int64_t dataBytes, uint16_t blockAlign);
bool FinalizeWavHeader(FILE *file, int64_t dataBytes, uint16_t blockAlign);
bool FinalizeWavHeader(std::ostream &file, int64_t dataBytes, uint16_t blockAlign);

}  // namespace so
