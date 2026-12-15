#include "../common/Utf8.h"
#include "ReaderTextHash.h"

#include "../crypto/sha256.h"

#include <cstdint>
#include <vector>

namespace sherpa_onnx {
namespace reader {

namespace {

/** UTF-8 → code points; any invalid / truncated sequence yields U+FFFD for one byte. */
std::vector<uint32_t> DecodeUtf8(const std::string& s) {
  std::vector<uint32_t> out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    out.push_back(sherpaonnx::Utf8DecodeLenient(s, i));
  }
  return out;
}

bool IsDropped(uint32_t cp) {
  return cp == 0x00AD || (cp >= 0x200B && cp <= 0x200D) || cp == 0x2060 || cp == 0xFEFF;
}

bool IsSingleQuote(uint32_t cp) {
  switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032:
    case 0x02BC: case 0x0060: case 0x00B4: case 0x2039: case 0x203A:
      return true;
    default:
      return false;
  }
}

bool IsDoubleQuote(uint32_t cp) {
  return (cp >= 0x201C && cp <= 0x201F) || cp == 0x2033 || cp == 0x00AB || cp == 0x00BB;
}

bool IsDash(uint32_t cp) { return (cp >= 0x2010 && cp <= 0x2015) || cp == 0x2212; }

bool IsSpace(uint32_t cp) {
  return (cp >= 0x0009 && cp <= 0x000D) || cp == 0x0020 || cp == 0x0085 || cp == 0x00A0 ||
         cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
         cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

}  // namespace

std::string NormalizeForHashV1(const std::string& utf8) {
  std::string out;
  out.reserve(utf8.size());
  bool pending_space = false;
  for (uint32_t cp : DecodeUtf8(utf8)) {
    if (IsDropped(cp)) continue;
    if (IsSpace(cp)) {
      pending_space = !out.empty();
      continue;
    }
    if (pending_space) {
      out.push_back(' ');
      pending_space = false;
    }
    if (IsSingleQuote(cp)) {
      out.push_back('\'');
    } else if (IsDoubleQuote(cp)) {
      out.push_back('"');
    } else if (IsDash(cp)) {
      out.push_back('-');
    } else if (cp == 0x2026) {
      out += "...";
    } else {
      sherpaonnx::Utf8Append(out, cp);
    }
  }
  return out;  // trailing space never emitted; leading skipped
}

std::string ShortSha256Hex(const std::string& bytes) {
  crypto::Sha256Context ctx;
  crypto::sha256_init(&ctx);
  crypto::sha256_update(&ctx, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
  uint8_t digest[32];
  crypto::sha256_final(&ctx, digest);
  static const char* kHex = "0123456789abcdef";
  std::string hex;
  hex.reserve(16);
  for (int i = 0; i < 8; ++i) {
    hex.push_back(kHex[digest[i] >> 4]);
    hex.push_back(kHex[digest[i] & 0xF]);
  }
  return hex;
}

std::string TextHashV1(const std::string& utf8) { return ShortSha256Hex(NormalizeForHashV1(utf8)); }

std::string ImageHashV1(const std::string& href) { return ShortSha256Hex("\x1Fimage:" + href); }

std::string SeparatorHashV1() { return ShortSha256Hex("\x1Fseparator"); }

}  // namespace reader
}  // namespace sherpa_onnx
