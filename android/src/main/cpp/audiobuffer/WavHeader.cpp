// Reading a RIFF payload above 2 GiB needs 64-bit file offsets on 32-bit Android.
#if defined(__ANDROID__) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif

#include "WavHeader.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <ostream>
#include <sys/stat.h>

namespace so {
namespace {

constexpr int kRiffSizeOffset = 4;
constexpr int kDataSizeOffset = 40;
constexpr int kEmptyRiffSize = kWavHeaderSize - 8;

uint16_t ReadLe16(const uint8_t *p) {
  return p[0] | (uint16_t{p[1]} << 8);
}

uint32_t ReadLe32(const uint8_t *p) {
  return ReadLe16(p) | (uint32_t{ReadLe16(p + 2)} << 16);
}

void WriteLe(uint8_t *p, uint32_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    p[i] = static_cast<uint8_t>(value >> (8 * i));
  }
}

bool BuildWavHeader(std::array<uint8_t, kWavHeaderSize> &header, int rate, int channels,
                    int bits, uint16_t format) {
  if (rate <= 0 || channels <= 0 ||
      !((format == 1 && bits == 16) || (format == 3 && bits == 32))) return false;
  const auto blockAlign = static_cast<uint64_t>(channels) * (bits / 8);
  const auto byteRate = blockAlign * rate;
  if (blockAlign > UINT16_MAX || byteRate > UINT32_MAX) return false;

  auto *p = header.data();
  std::memcpy(p, "RIFF", 4);
  WriteLe(p + kRiffSizeOffset, kEmptyRiffSize, 4);
  std::memcpy(p + 8, "WAVEfmt ", 8);
  WriteLe(p + 16, 16, 4);
  WriteLe(p + 20, format, 2);
  WriteLe(p + 22, channels, 2);
  WriteLe(p + 24, rate, 4);
  WriteLe(p + 28, static_cast<uint32_t>(byteRate), 4);
  WriteLe(p + 32, static_cast<uint32_t>(blockAlign), 2);
  WriteLe(p + 34, bits, 2);
  std::memcpy(p + 36, "data", 4);
  WriteLe(p + kDataSizeOffset, 0, 4);
  return true;
}

template <typename WriteAt>
bool FinalizeSizes(int64_t dataBytes, uint16_t blockAlign, WriteAt writeAt) {
  const auto dataSize = WavDataSizeForHeader(dataBytes, blockAlign);
  if (!dataSize) return false;
  uint8_t size[4];
  WriteLe(size, *dataSize + kEmptyRiffSize, 4);
  if (!writeAt(kRiffSizeOffset, size)) return false;
  WriteLe(size, *dataSize, 4);
  return writeAt(kDataSizeOffset, size);
}

}  // namespace

WavHeader ParseWavHeader(FILE *file) {
  WavHeader info;
  uint8_t riff[12];
  if (!file || fread(riff, 1, sizeof(riff), file) != sizeof(riff) ||
      std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return {};

  uint16_t blockAlign = 0;
  uint8_t chunk[8];
  while (fread(chunk, 1, sizeof(chunk), file) == sizeof(chunk)) {
    const uint32_t size = ReadLe32(chunk + 4);
    uint64_t skip = uint64_t{size} + (size & 1);
    if (std::memcmp(chunk, "fmt ", 4) == 0) {
      uint8_t fmt[16];
      if (size < sizeof(fmt) || fread(fmt, 1, sizeof(fmt), file) != sizeof(fmt)) return {};
      const uint32_t rate = ReadLe32(fmt + 4);
      if (rate == 0 || rate > static_cast<uint32_t>(std::numeric_limits<int>::max())) return {};
      info.audioFormat = ReadLe16(fmt);
      info.channels = ReadLe16(fmt + 2);
      info.sampleRate = static_cast<int>(rate);
      blockAlign = ReadLe16(fmt + 12);
      info.bitsPerSample = ReadLe16(fmt + 14);
      if (info.channels == 0 || blockAlign == 0) return {};
      skip -= sizeof(fmt);
    } else if (std::memcmp(chunk, "data", 4) == 0) {
      const auto offset = ftello(file);
      if (blockAlign == 0 || offset < 0) return {};
      int64_t dataBytes = size;
      struct stat st {};
      if (fstat(fileno(file), &st) == 0 && S_ISREG(st.st_mode)) {
        if (offset > st.st_size) return {};
        const int64_t available = st.st_size - offset;
        dataBytes = size == UINT32_MAX ? available : std::min<int64_t>(size, available);
      }
      info.dataOffset = offset;
      info.dataSize = dataBytes - dataBytes % blockAlign;
      info.valid = true;
      return info;
    }
    if (skip > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        (skip != 0 && fseeko(file, static_cast<off_t>(skip), SEEK_CUR) != 0)) return {};
  }
  return {};
}

bool WriteWavHeader(FILE *file, int rate, int channels, int bits, uint16_t format) {
  std::array<uint8_t, kWavHeaderSize> header;
  return BuildWavHeader(header, rate, channels, bits, format) &&
         fwrite(header.data(), 1, header.size(), file) == header.size();
}

bool WriteWavHeader(std::ostream &file, int rate, int channels, int bits, uint16_t format) {
  std::array<uint8_t, kWavHeaderSize> header;
  return BuildWavHeader(header, rate, channels, bits, format) &&
         static_cast<bool>(file.write(reinterpret_cast<const char *>(header.data()), header.size()));
}

std::optional<uint32_t> WavDataSizeForHeader(int64_t dataBytes, uint16_t blockAlign) {
  if (dataBytes < 0 || blockAlign == 0 || (blockAlign & 1)) return std::nullopt;
  constexpr uint32_t maxDataSize = UINT32_MAX - kEmptyRiffSize;
  const uint32_t maxAlignedSize = maxDataSize - maxDataSize % blockAlign;
  if (dataBytes > maxAlignedSize) return maxAlignedSize;
  if (dataBytes % blockAlign != 0) return std::nullopt;
  return static_cast<uint32_t>(dataBytes);
}

bool FinalizeWavHeader(FILE *file, int64_t dataBytes, uint16_t blockAlign) {
  return FinalizeSizes(dataBytes, blockAlign, [file](int offset, const uint8_t *size) {
    return fseek(file, offset, SEEK_SET) == 0 && fwrite(size, 1, 4, file) == 4;
  });
}

bool FinalizeWavHeader(std::ostream &file, int64_t dataBytes, uint16_t blockAlign) {
  return FinalizeSizes(dataBytes, blockAlign, [&file](int offset, const uint8_t *size) {
    file.seekp(offset, std::ios::beg);
    return static_cast<bool>(file.write(reinterpret_cast<const char *>(size), 4));
  });
}

}  // namespace so
