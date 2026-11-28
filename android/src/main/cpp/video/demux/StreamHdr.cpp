#include "demux/StreamHdr.h"

#include <cstring>
#include <string>

namespace sherpa_onnx {
namespace video {

namespace {

constexpr int kHevcPrefixSei = 39;
constexpr int kHevcSuffixSei = 40;
constexpr int kSeiMasteringDisplay = 137;
constexpr int kSeiContentLight = 144;

uint32_t Be16(const uint8_t* p) { return (static_cast<uint32_t>(p[0]) << 8) | p[1]; }
uint32_t Be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint32_t Tag(const char* s) { return Be32(reinterpret_cast<const uint8_t*>(s)); }

/** NAL payload without emulation prevention bytes (00 00 03 -> 00 00). */
std::vector<uint8_t> Rbsp(const uint8_t* p, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n);
  int zeros = 0;
  for (size_t i = 0; i < n; ++i) {
    if (zeros >= 2 && p[i] == 3) {
      zeros = 0;
      continue;
    }
    out.push_back(p[i]);
    zeros = p[i] == 0 ? zeros + 1 : 0;
  }
  return out;
}

void Mastering(const uint8_t* q, HdrStaticInfo* out) {
  // HEVC order: G, B, R primaries (x, y in 0.00002), white point, luminance
  // max / min in 0.0001 cd/m2. HdrStaticInfo is R, G, B, W.
  const double k = 0.00002;
  const double gx = Be16(q) * k, gy = Be16(q + 2) * k;
  const double bx = Be16(q + 4) * k, by = Be16(q + 6) * k;
  const double rx = Be16(q + 8) * k, ry = Be16(q + 10) * k;
  const double wx = Be16(q + 12) * k, wy = Be16(q + 14) * k;
  const double prim[8] = {rx, ry, gx, gy, bx, by, wx, wy};
  std::memcpy(out->primaries, prim, sizeof(prim));
  out->maxLuminance = Be32(q + 16) * 0.0001;
  out->minLuminance = Be32(q + 20) * 0.0001;
  out->hasMastering = true;
}

struct Box {
  uint32_t type = 0;
  const uint8_t* payload = nullptr;
  size_t size = 0;
};

bool NextBox(const uint8_t** p, const uint8_t* end, Box* out) {
  if (end - *p < 8) return false;
  uint64_t size = Be32(*p);
  size_t header = 8;
  const size_t avail = static_cast<size_t>(end - *p);
  if (size == 1) {
    if (avail < 16) return false;
    size = (static_cast<uint64_t>(Be32(*p + 8)) << 32) | Be32(*p + 12);
    header = 16;
  } else if (size == 0) {
    size = avail;
  }
  if (size < header || size > avail) return false;
  out->type = Be32(*p + 4);
  out->payload = *p + header;
  out->size = static_cast<size_t>(size) - header;
  *p += size;
  return true;
}

bool Child(const Box& parent, const char* type, Box* out) {
  const uint8_t* p = parent.payload;
  const uint8_t* end = parent.payload + parent.size;
  Box b;
  while (NextBox(&p, end, &b)) {
    if (b.type == Tag(type)) {
      *out = b;
      return true;
    }
  }
  return false;
}

}  // namespace

bool ParseHevcHdrSei(const uint8_t* nal, size_t size, HdrStaticInfo* out) {
  if (size < 3) return false;
  const int type = (nal[0] >> 1) & 0x3f;
  if (type != kHevcPrefixSei && type != kHevcSuffixSei) return false;
  const std::vector<uint8_t> r = Rbsp(nal + 2, size - 2);
  size_t i = 0;
  bool found = false;
  while (i + 2 <= r.size()) {
    if (r[i] == 0x80 && i + 1 == r.size()) break;  // rbsp trailing bits
    uint32_t pt = 0;
    while (i < r.size() && r[i] == 0xff) {
      pt += 255;
      ++i;
    }
    if (i >= r.size()) break;
    pt += r[i++];
    uint32_t ps = 0;
    while (i < r.size() && r[i] == 0xff) {
      ps += 255;
      ++i;
    }
    if (i >= r.size()) break;
    ps += r[i++];
    if (ps > r.size() - i) break;
    const uint8_t* q = r.data() + i;
    if (pt == kSeiMasteringDisplay && ps >= 24 && !out->hasMastering) {
      Mastering(q, out);
      found = true;
    } else if (pt == kSeiContentLight && ps >= 4 && !out->hasContentLight) {
      out->maxCll = static_cast<int>(Be16(q));
      out->maxFall = static_cast<int>(Be16(q + 2));
      out->hasContentLight = true;
      found = true;
    }
    i += ps;
  }
  return found;
}

void ScanHevcConfigForHdr(const uint8_t* c, size_t size, HdrStaticInfo* out) {
  if (size < 23 || c[0] != 1) {
    // Annex-B parameter sets (some muxers store those).
    ScanHevcAccessUnitForHdr(c, size, 0, out);
    return;
  }
  const int arrays = c[22];
  size_t p = 23;
  for (int a = 0; a < arrays && p + 3 <= size; ++a) {
    const uint32_t count = Be16(c + p + 1);
    p += 3;
    for (uint32_t k = 0; k < count && p + 2 <= size; ++k) {
      const uint32_t len = Be16(c + p);
      p += 2;
      if (len > size - p) return;
      ParseHevcHdrSei(c + p, len, out);
      p += len;
    }
  }
}

void ScanHevcAccessUnitForHdr(const uint8_t* d, size_t size, int lengthSize,
                              HdrStaticInfo* out) {
  if (lengthSize >= 1 && lengthSize <= 4) {
    size_t p = 0;
    while (p + static_cast<size_t>(lengthSize) <= size) {
      uint32_t len = 0;
      for (int k = 0; k < lengthSize; ++k) len = (len << 8) | d[p + k];
      p += static_cast<size_t>(lengthSize);
      if (len > size - p) return;
      ParseHevcHdrSei(d + p, len, out);
      p += len;
    }
    return;
  }
  // Annex-B: NAL units between 00 00 01 start codes.
  size_t i = 0;
  auto start = [&](size_t at) {
    return at + 3 <= size && d[at] == 0 && d[at + 1] == 0 && d[at + 2] == 1;
  };
  while (i < size && !start(i)) ++i;
  while (i < size) {
    const size_t nal = i + 3;
    size_t j = nal;
    while (j < size && !start(j)) ++j;
    size_t end = j;
    while (end > nal && d[end - 1] == 0) --end;  // the 00 of a 4-byte start code
    if (end > nal) ParseHevcHdrSei(d + nal, end - nal, out);
    i = j;
  }
}

bool ParseDolbyVisionRecord(const uint8_t* r, size_t size, DolbyVisionConfig* out) {
  if (size < 5) return false;
  const uint32_t v = Be16(r + 2);
  out->profile = static_cast<int>((v >> 9) & 0x7f);
  out->level = static_cast<int>((v >> 3) & 0x3f);
  out->rpu = ((v >> 2) & 1) != 0;
  out->enhancementLayer = ((v >> 1) & 1) != 0;
  out->baseLayer = (v & 1) != 0;
  out->compatibility = (r[4] >> 4) & 0x0f;
  return true;
}

StreamLogCurve LogCurveFromName(const char* name, size_t length) {
  const std::string s(name, length);
  // A NUL-padded value is the same key.
  const std::string v = s.substr(0, s.find('\0'));
  if (v == "com.apple.rec2020.apple-log") return StreamLogCurve::AppleLog;
  if (v == "com.apple.apple-wide-gamut.apple-log") return StreamLogCurve::AppleLog2;
  return StreamLogCurve::None;
}

StreamLogCurve FindMovLogCurve(const uint8_t* moov, size_t size) {
  Box root{Tag("moov"), moov, size};
  const uint8_t* p = root.payload;
  const uint8_t* end = root.payload + root.size;
  Box trak;
  while (NextBox(&p, end, &trak)) {
    if (trak.type != Tag("trak")) continue;
    Box mdia, hdlr, minf, stbl, stsd;
    if (!Child(trak, "mdia", &mdia) || !Child(mdia, "hdlr", &hdlr) || hdlr.size < 12 ||
        Be32(hdlr.payload + 8) != Tag("vide")) {
      continue;
    }
    if (!Child(mdia, "minf", &minf) || !Child(minf, "stbl", &stbl) ||
        !Child(stbl, "stsd", &stsd) || stsd.size < 8) {
      return StreamLogCurve::None;
    }
    // Full box (4) + entry count (4), then the visual sample entries: 78
    // bytes of fields after their box header, then child atoms.
    const uint8_t* e = stsd.payload + 8;
    const uint8_t* eend = stsd.payload + stsd.size;
    Box entry;
    while (NextBox(&e, eend, &entry)) {
      if (entry.size < 78) continue;
      Box atoms{entry.type, entry.payload + 78, entry.size - 78};
      Box logs;
      if (Child(atoms, "logs", &logs)) {
        return LogCurveFromName(reinterpret_cast<const char*>(logs.payload), logs.size);
      }
    }
    return StreamLogCurve::None;
  }
  return StreamLogCurve::None;
}

bool ReadMoovPayload(const PreadFn& pread, int64_t fileSize, std::vector<uint8_t>* out) {
  constexpr uint64_t kMaxMoov = 64ull << 20;
  int64_t off = 0;
  uint8_t hdr[16];
  while (off + 8 <= fileSize) {
    const int64_t n = pread(hdr, sizeof(hdr), off);
    if (n < 8) return false;
    uint64_t size = Be32(hdr);
    uint64_t header = 8;
    if (size == 1) {
      if (n < 16) return false;
      size = (static_cast<uint64_t>(Be32(hdr + 8)) << 32) | Be32(hdr + 12);
      header = 16;
    } else if (size == 0) {
      size = static_cast<uint64_t>(fileSize - off);
    }
    if (size < header || size > static_cast<uint64_t>(fileSize - off)) return false;
    if (Be32(hdr + 4) == Tag("moov")) {
      const uint64_t payload = size - header;
      if (payload > kMaxMoov) return false;
      out->resize(static_cast<size_t>(payload));
      return pread(out->data(), out->size(), off + static_cast<int64_t>(header)) ==
             static_cast<int64_t>(out->size());
    }
    off += static_cast<int64_t>(size);
  }
  return false;
}

}  // namespace video
}  // namespace sherpa_onnx
