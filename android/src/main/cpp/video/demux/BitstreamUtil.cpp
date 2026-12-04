#include "demux/BitstreamUtil.h"

#include <cstring>

namespace sherpa_onnx {
namespace video {
namespace {

/** MSB-first reader over an RBSP (emulation prevention bytes already gone). */
class RbspReader {
 public:
  RbspReader(const uint8_t* data, size_t size) : d_(data), n_(size) {}
  bool ok() const { return !bad_; }
  uint32_t Bits(int count) {
    uint32_t v = 0;
    for (int i = 0; i < count; ++i) {
      v = (v << 1) | Bit();
    }
    return v;
  }
  uint32_t Bit() {
    if (pos_ >= n_ * 8) {
      bad_ = true;
      return 0;
    }
    const uint32_t b = (d_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1u;
    ++pos_;
    return b;
  }
  uint32_t Ue() {
    int zeros = 0;
    while (!bad_ && Bit() == 0) {
      if (++zeros > 31) {
        bad_ = true;
        return 0;
      }
    }
    if (bad_ || zeros == 0) {
      return 0;
    }
    return ((1u << zeros) - 1u) + Bits(zeros);
  }
  void Se() { Ue(); }

 private:
  const uint8_t* d_;
  size_t n_;
  size_t pos_ = 0;
  bool bad_ = false;
};

/** SPS NAL (header byte included) -> RBSP payload after the header byte. */
std::vector<uint8_t> UnescapeRbsp(const std::vector<uint8_t>& nal) {
  std::vector<uint8_t> out;
  out.reserve(nal.size());
  int zeros = 0;
  for (size_t i = 1; i < nal.size(); ++i) {
    const uint8_t b = nal[i];
    if (zeros >= 2 && b == 0x03) {
      zeros = 0;
      continue;
    }
    zeros = b == 0 ? zeros + 1 : 0;
    out.push_back(b);
  }
  return out;
}

void SkipScalingList(RbspReader* r, int size) {
  int last = 8;
  int next = 8;
  for (int j = 0; j < size && r->ok(); ++j) {
    if (next != 0) {
      const uint32_t k = r->Ue();  // delta_scale = se(v), mapped back below
      const int delta = (k & 1u) ? static_cast<int>((k + 1) >> 1)
                                 : -static_cast<int>(k >> 1);
      next = (last + delta + 256) % 256;
    }
    last = next == 0 ? last : next;
  }
}

/** H.264 7.3.2.1.1 up to `video_signal_type`. False when the SPS is cut short. */
bool ParseH264SpsColour(const std::vector<uint8_t>& nal, ColorDescription* out) {
  if (nal.size() < 5 || (nal[0] & 0x1f) != 7) {
    return false;
  }
  const std::vector<uint8_t> rbsp = UnescapeRbsp(nal);
  RbspReader r(rbsp.data(), rbsp.size());
  const uint32_t profile = r.Bits(8);
  r.Bits(16);  // constraint flags + level_idc
  r.Ue();      // seq_parameter_set_id
  switch (profile) {
    case 100: case 110: case 122: case 244: case 44: case 83: case 86:
    case 118: case 128: case 138: case 139: case 134: case 135: {
      const uint32_t chroma = r.Ue();
      if (chroma == 3) {
        r.Bit();  // separate_colour_plane_flag
      }
      r.Ue();     // bit_depth_luma_minus8
      r.Ue();     // bit_depth_chroma_minus8
      r.Bit();    // qpprime_y_zero_transform_bypass_flag
      if (r.Bit()) {  // seq_scaling_matrix_present_flag
        const int lists = chroma != 3 ? 8 : 12;
        for (int i = 0; i < lists && r.ok(); ++i) {
          if (r.Bit()) {
            SkipScalingList(&r, i < 6 ? 16 : 64);
          }
        }
      }
      break;
    }
    default:
      break;
  }
  r.Ue();  // log2_max_frame_num_minus4
  const uint32_t pocType = r.Ue();
  if (pocType == 0) {
    r.Ue();
  } else if (pocType == 1) {
    r.Bit();
    r.Se();
    r.Se();
    const uint32_t cycle = r.Ue();
    if (cycle > 255) {
      return false;
    }
    for (uint32_t i = 0; i < cycle && r.ok(); ++i) {
      r.Se();
    }
  }
  r.Ue();   // max_num_ref_frames
  r.Bit();  // gaps_in_frame_num_value_allowed_flag
  r.Ue();   // pic_width_in_mbs_minus1
  r.Ue();   // pic_height_in_map_units_minus1
  if (!r.Bit()) {  // frame_mbs_only_flag
    r.Bit();       // mb_adaptive_frame_field_flag
  }
  r.Bit();         // direct_8x8_inference_flag
  if (r.Bit()) {   // frame_cropping_flag
    r.Ue();
    r.Ue();
    r.Ue();
    r.Ue();
  }
  if (!r.Bit()) {  // vui_parameters_present_flag
    return r.ok();
  }
  if (r.Bit()) {   // aspect_ratio_info_present_flag
    if (r.Bits(8) == 255) {
      r.Bits(32);  // sar_width, sar_height
    }
  }
  if (r.Bit()) {   // overscan_info_present_flag
    r.Bit();
  }
  if (!r.ok()) {
    return false;
  }
  if (!r.Bit()) {  // video_signal_type_present_flag
    return r.ok();
  }
  r.Bits(3);       // video_format
  const uint32_t fullRange = r.Bit();
  const bool described = r.Bit() != 0;
  uint32_t primaries = 2;
  uint32_t transfer = 2;
  uint32_t matrix = 2;
  if (described) {
    primaries = r.Bits(8);
    transfer = r.Bits(8);
    matrix = r.Bits(8);
  }
  if (!r.ok()) {
    return false;
  }
  out->primaries = static_cast<int>(primaries);
  out->transfer = static_cast<int>(transfer);
  out->matrix = static_cast<int>(matrix);
  out->range = fullRange ? 2 : 1;
  return true;
}

bool ReadU16(const uint8_t* p, size_t n, size_t off, uint16_t* out) {
  if (off + 2 > n) {
    return false;
  }
  *out = static_cast<uint16_t>((p[off] << 8) | p[off + 1]);
  return true;
}

/**
 * True when `data` is, end to end, a run of `nalLenSize`-byte length-prefixed
 * NAL units: every length stays inside the buffer, no NAL is shorter than its
 * two header bytes, and the last NAL ends on the last byte. A NAL of 256..511
 * bytes has a prefix that reads `00 00 01 xx`, so the first bytes alone cannot
 * tell this framing from Annex-B; the whole-buffer walk can.
 */
bool WalksAsLengthPrefixed(const uint8_t* data, size_t size, int nalLenSize) {
  if (data == nullptr || nalLenSize < 1 || nalLenSize > 4 || size == 0) {
    return false;
  }
  const size_t prefix = static_cast<size_t>(nalLenSize);
  size_t i = 0;
  while (i < size) {
    if (i + prefix > size) {
      return false;
    }
    size_t n = 0;
    for (size_t b = 0; b < prefix; ++b) {
      n = (n << 8) | data[i + b];
    }
    i += prefix;
    if (n < 2 || n > size - i) {
      return false;
    }
    i += n;
  }
  return true;
}

Status LengthPrefixedToAnnexBImpl(const uint8_t* data, size_t size,
                                  int nalLenSize, std::vector<uint8_t>* out) {
  if (out == nullptr || nalLenSize < 1 || nalLenSize > 4) {
    return Status::Fail(kErrInvalidArgument, "nal length size");
  }
  out->clear();
  size_t i = 0;
  while (i + static_cast<size_t>(nalLenSize) <= size) {
    uint32_t nalSize = 0;
    for (int b = 0; b < nalLenSize; ++b) {
      nalSize = (nalSize << 8) | data[i + static_cast<size_t>(b)];
    }
    i += static_cast<size_t>(nalLenSize);
    if (i + nalSize > size) {
      return Status::Fail(kErrFileCorrupt, "truncated AVCC NAL");
    }
    out->insert(out->end(), {0, 0, 0, 1});
    out->insert(out->end(), data + i, data + i + nalSize);
    i += nalSize;
  }
  return Status::Ok();
}

const uint8_t* FindStart(const uint8_t* data, size_t size, size_t from,
                         size_t* scSize) {
  for (size_t i = from; i + 3 < size; ++i) {
    if (data[i] == 0 && data[i + 1] == 0) {
      if (data[i + 2] == 1) {
        *scSize = 3;
        return data + i;
      }
      if (i + 3 < size && data[i + 2] == 0 && data[i + 3] == 1) {
        *scSize = 4;
        return data + i;
      }
    }
  }
  return nullptr;
}

}  // namespace

bool BitstreamUtil::LooksAnnexB(const uint8_t* data, size_t size) {
  if (size < 4) {
    return false;
  }
  return (data[0] == 0 && data[1] == 0 && data[2] == 1) ||
         (data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1);
}

bool BitstreamUtil::LooksAvcc(const uint8_t* data, size_t size) {
  if (size < 5) {
    return false;
  }
  if (WalksAsLengthPrefixed(data, size, 4)) {
    return true;
  }
  if (LooksAnnexB(data, size)) {
    return false;
  }
  uint32_t n = (static_cast<uint32_t>(data[0]) << 24) |
               (static_cast<uint32_t>(data[1]) << 16) |
               (static_cast<uint32_t>(data[2]) << 8) | data[3];
  return n > 0 && n + 4 <= size;
}

Status BitstreamUtil::AvccToAnnexB(const uint8_t* data, size_t size,
                                   std::vector<uint8_t>* out) {
  return LengthPrefixedToAnnexBImpl(data, size, 4, out);
}

Status BitstreamUtil::LengthPrefixedToAnnexB(const uint8_t* data, size_t size,
                                             int nalLenSize,
                                             std::vector<uint8_t>* out) {
  return LengthPrefixedToAnnexBImpl(data, size, nalLenSize, out);
}

int BitstreamUtil::NalLengthSize(VideoCodec codec,
                                 const std::vector<uint8_t>& config) {
  // avcC: [4] = 0b111111xx ; hvcC: [21] = ... 0b000000xx (lengthSizeMinusOne).
  if (codec == VideoCodec::H264 && config.size() >= 7 && config[0] == 1) {
    return (config[4] & 0x03) + 1;
  }
  if (codec == VideoCodec::Hevc && config.size() >= 23 && config[0] == 1) {
    return (config[21] & 0x03) + 1;
  }
  return 4;
}

bool BitstreamUtil::LooksLengthPrefixed(const uint8_t* data, size_t size,
                                        int nalLenSize) {
  if (nalLenSize < 1 || nalLenSize > 4 ||
      size <= static_cast<size_t>(nalLenSize)) {
    return false;
  }
  if (WalksAsLengthPrefixed(data, size, nalLenSize)) {
    return true;
  }
  if (LooksAnnexB(data, size)) {
    return false;
  }
  uint32_t n = 0;
  for (int b = 0; b < nalLenSize; ++b) {
    n = (n << 8) | data[b];
  }
  return n > 0 && static_cast<size_t>(n) + static_cast<size_t>(nalLenSize) <= size;
}

Status BitstreamUtil::SampleToAnnexB(VideoCodec codec,
                                     const std::vector<uint8_t>& config,
                                     const uint8_t* data, size_t size,
                                     std::vector<uint8_t>* out,
                                     bool* converted) {
  if (converted != nullptr) {
    *converted = false;
  }
  if (out == nullptr || codec == VideoCodec::Vp9) {
    return Status::Ok();
  }
  const int nalLen = NalLengthSize(codec, config);
  if (!LooksLengthPrefixed(data, size, nalLen)) {
    return Status::Ok();
  }
  auto st = LengthPrefixedToAnnexBImpl(data, size, nalLen, out);
  if (st.ok && converted != nullptr) {
    *converted = true;
  }
  return st;
}

Status BitstreamUtil::SampleToAnnexBInto(VideoCodec codec,
                                         const std::vector<uint8_t>& config,
                                         const uint8_t* data, size_t size,
                                         uint8_t* dst, size_t cap,
                                         size_t* written, bool* converted) {
  if (converted != nullptr) {
    *converted = false;
  }
  if (written != nullptr) {
    *written = 0;
  }
  if (dst == nullptr || codec == VideoCodec::Vp9) {
    return Status::Ok();
  }
  const int nalLen = NalLengthSize(codec, config);
  if (!LooksLengthPrefixed(data, size, nalLen)) {
    return Status::Ok();
  }
  const size_t prefix = static_cast<size_t>(nalLen);
  size_t i = 0;
  size_t o = 0;
  while (i + prefix <= size) {
    size_t nalSize = 0;
    for (size_t b = 0; b < prefix; ++b) {
      nalSize = (nalSize << 8) | data[i + b];
    }
    i += prefix;
    if (i + nalSize > size) {
      return Status::Fail(kErrFileCorrupt, "truncated AVCC NAL");
    }
    if (o + 4 + nalSize > cap) {
      return Status::Fail(kErrDecodeFailed, "input size");
    }
    dst[o] = 0;
    dst[o + 1] = 0;
    dst[o + 2] = 0;
    dst[o + 3] = 1;
    std::memcpy(dst + o + 4, data + i, nalSize);
    o += 4 + nalSize;
    i += nalSize;
  }
  if (converted != nullptr) {
    *converted = true;
  }
  if (written != nullptr) {
    *written = o;
  }
  return Status::Ok();
}

Status BitstreamUtil::StripHevcParameterSets(const uint8_t* data, size_t size,
                                             bool annexB, int nalLenSize,
                                             std::vector<uint8_t>* out,
                                             bool* stripped) {
  if (stripped != nullptr) {
    *stripped = false;
  }
  if (out == nullptr || data == nullptr) {
    return Status::Fail(kErrInvalidArgument, "StripHevcParameterSets");
  }
  auto isParamSet = [](uint8_t firstNalByte) {
    const int type = (firstNalByte >> 1) & 0x3f;
    return type >= 32 && type <= 34;  // VPS, SPS, PPS
  };
  std::vector<uint8_t> kept;
  bool dropped = false;
  if (annexB) {
    size_t sc = 0;
    const uint8_t* start = FindStart(data, size, 0, &sc);
    if (start == nullptr) {
      return Status::Ok();
    }
    while (start != nullptr) {
      const size_t begin = static_cast<size_t>(start - data);
      const size_t nalOff = begin + sc;
      size_t nextSc = 0;
      const uint8_t* next = FindStart(data, size, nalOff, &nextSc);
      const size_t end = next ? static_cast<size_t>(next - data) : size;
      if (nalOff < end && isParamSet(data[nalOff])) {
        dropped = true;
      } else {
        kept.insert(kept.end(), data + begin, data + end);
      }
      start = next;
      sc = nextSc;
    }
  } else {
    if (!WalksAsLengthPrefixed(data, size, nalLenSize)) {
      return Status::Ok();
    }
    const size_t prefix = static_cast<size_t>(nalLenSize);
    size_t i = 0;
    while (i < size) {
      size_t n = 0;
      for (size_t b = 0; b < prefix; ++b) {
        n = (n << 8) | data[i + b];
      }
      if (isParamSet(data[i + prefix])) {
        dropped = true;
      } else {
        kept.insert(kept.end(), data + i, data + i + prefix + n);
      }
      i += prefix + n;
    }
  }
  if (dropped) {
    *out = std::move(kept);
    if (stripped != nullptr) {
      *stripped = true;
    }
  }
  return Status::Ok();
}

Status BitstreamUtil::AnnexBToAvcc(const uint8_t* data, size_t size,
                                   std::vector<uint8_t>* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "AnnexBToAvcc");
  }
  out->clear();
  size_t sc = 0;
  const uint8_t* start = FindStart(data, size, 0, &sc);
  if (start == nullptr) {
    return Status::Fail(kErrFileCorrupt, "no Annex-B start code");
  }
  while (start != nullptr) {
    const size_t nalOff = static_cast<size_t>(start - data) + sc;
    size_t nextSc = 0;
    const uint8_t* next = FindStart(data, size, nalOff, &nextSc);
    const size_t nalEnd = next ? static_cast<size_t>(next - data) : size;
    const uint32_t nalSize = static_cast<uint32_t>(nalEnd - nalOff);
    out->push_back(static_cast<uint8_t>(nalSize >> 24));
    out->push_back(static_cast<uint8_t>(nalSize >> 16));
    out->push_back(static_cast<uint8_t>(nalSize >> 8));
    out->push_back(static_cast<uint8_t>(nalSize));
    out->insert(out->end(), data + nalOff, data + nalEnd);
    start = next;
    sc = nextSc;
  }
  return Status::Ok();
}

NalInfo BitstreamUtil::InspectH264AccessUnit(const uint8_t* data, size_t size,
                                             bool avcc) {
  NalInfo info;
  auto consider = [&](const uint8_t* nal, size_t n) {
    if (n == 0) {
      return;
    }
    const uint8_t hdr = nal[0];
    const uint8_t nalRef = (hdr >> 5) & 0x3;
    const uint8_t type = hdr & 0x1f;
    info.nalType = type;
    if (type == 5) {
      info.isKey = true;
    }
    if (nalRef == 0 && type != 6 && type != 9) {
      info.isNonRef = true;
    }
  };
  if (avcc) {
    size_t i = 0;
    while (i + 4 <= size) {
      uint32_t n = (static_cast<uint32_t>(data[i]) << 24) |
                   (static_cast<uint32_t>(data[i + 1]) << 16) |
                   (static_cast<uint32_t>(data[i + 2]) << 8) | data[i + 3];
      i += 4;
      if (i + n > size) {
        break;
      }
      consider(data + i, n);
      i += n;
    }
  } else {
    size_t sc = 0;
    const uint8_t* start = FindStart(data, size, 0, &sc);
    while (start) {
      const size_t nalOff = static_cast<size_t>(start - data) + sc;
      size_t nsc = 0;
      const uint8_t* next = FindStart(data, size, nalOff, &nsc);
      const size_t nalEnd = next ? static_cast<size_t>(next - data) : size;
      consider(data + nalOff, nalEnd - nalOff);
      start = next;
      sc = nsc;
    }
  }
  return info;
}

NalInfo BitstreamUtil::InspectHevcAccessUnit(const uint8_t* data, size_t size,
                                             bool avcc) {
  NalInfo info;
  auto consider = [&](const uint8_t* nal, size_t n) {
    if (n < 2) {
      return;
    }
    const uint8_t type = (nal[0] >> 1) & 0x3f;
    info.nalType = type;
    // IRAP: 16–21 (BLA/IDR/CRA)
    if (type >= 16 && type <= 21) {
      info.isKey = true;
    }
    // TRAIL_N / TSA_N / STSA_N / RADL_N / RASL_N even types 0,2,4,6,8
    if (type <= 9 && (type % 2) == 0) {
      info.isNonRef = true;
    }
  };
  if (avcc) {
    size_t i = 0;
    while (i + 4 <= size) {
      uint32_t n = (static_cast<uint32_t>(data[i]) << 24) |
                   (static_cast<uint32_t>(data[i + 1]) << 16) |
                   (static_cast<uint32_t>(data[i + 2]) << 8) | data[i + 3];
      i += 4;
      if (i + n > size) {
        break;
      }
      consider(data + i, n);
      i += n;
    }
  } else {
    size_t sc = 0;
    const uint8_t* start = FindStart(data, size, 0, &sc);
    while (start) {
      const size_t nalOff = static_cast<size_t>(start - data) + sc;
      size_t nsc = 0;
      const uint8_t* next = FindStart(data, size, nalOff, &nsc);
      const size_t nalEnd = next ? static_cast<size_t>(next - data) : size;
      consider(data + nalOff, nalEnd - nalOff);
      start = next;
      sc = nsc;
    }
  }
  return info;
}

Status BitstreamUtil::ExtractH264ParameterSets(
    const std::vector<uint8_t>& avcc, std::vector<std::vector<uint8_t>>* sps,
    std::vector<std::vector<uint8_t>>* pps) {
  if (sps == nullptr || pps == nullptr) {
    return Status::Fail(kErrInvalidArgument, "ExtractH264ParameterSets");
  }
  sps->clear();
  pps->clear();
  if (avcc.size() < 7 || avcc[0] != 1) {
    return Status::Fail(kErrFileCorrupt, "avcC");
  }
  size_t i = 5;
  const int naluLen = (avcc[4] & 3) + 1;
  (void)naluLen;
  const int numSps = avcc[i++] & 0x1f;
  for (int s = 0; s < numSps; ++s) {
    uint16_t len = 0;
    if (!ReadU16(avcc.data(), avcc.size(), i, &len)) {
      return Status::Fail(kErrFileCorrupt, "avcC sps len");
    }
    i += 2;
    if (i + len > avcc.size()) {
      return Status::Fail(kErrFileCorrupt, "avcC sps");
    }
    sps->emplace_back(avcc.begin() + static_cast<std::ptrdiff_t>(i),
                      avcc.begin() + static_cast<std::ptrdiff_t>(i + len));
    i += len;
  }
  if (i >= avcc.size()) {
    return Status::Ok();
  }
  const int numPps = avcc[i++];
  for (int p = 0; p < numPps; ++p) {
    uint16_t len = 0;
    if (!ReadU16(avcc.data(), avcc.size(), i, &len)) {
      return Status::Fail(kErrFileCorrupt, "avcC pps len");
    }
    i += 2;
    if (i + len > avcc.size()) {
      return Status::Fail(kErrFileCorrupt, "avcC pps");
    }
    pps->emplace_back(avcc.begin() + static_cast<std::ptrdiff_t>(i),
                      avcc.begin() + static_cast<std::ptrdiff_t>(i + len));
    i += len;
  }
  return Status::Ok();
}

bool BitstreamUtil::ReadH264SpsColour(const std::vector<uint8_t>& avcc,
                                      ColorDescription* out) {
  if (out == nullptr) {
    return false;
  }
  std::vector<std::vector<uint8_t>> sps;
  std::vector<std::vector<uint8_t>> pps;
  if (!ExtractH264ParameterSets(avcc, &sps, &pps).ok) {
    return false;
  }
  for (const auto& nal : sps) {
    ColorDescription c;
    if (ParseH264SpsColour(nal, &c)) {
      *out = c;
      return true;
    }
  }
  return false;
}

Status BitstreamUtil::ExtractHevcParameterSets(
    const std::vector<uint8_t>& hvcc, std::vector<std::vector<uint8_t>>* vps,
    std::vector<std::vector<uint8_t>>* sps,
    std::vector<std::vector<uint8_t>>* pps) {
  if (vps == nullptr || sps == nullptr || pps == nullptr) {
    return Status::Fail(kErrInvalidArgument, "ExtractHevcParameterSets");
  }
  vps->clear();
  sps->clear();
  pps->clear();
  if (hvcc.size() < 23 || hvcc[0] != 1) {
    return Status::Fail(kErrFileCorrupt, "hvcC");
  }
  size_t i = 22;
  const int numArrays = hvcc[i++];
  for (int a = 0; a < numArrays; ++a) {
    if (i >= hvcc.size()) {
      return Status::Fail(kErrFileCorrupt, "hvcC array");
    }
    const uint8_t nalType = hvcc[i++] & 0x3f;
    uint16_t numNals = 0;
    if (!ReadU16(hvcc.data(), hvcc.size(), i, &numNals)) {
      return Status::Fail(kErrFileCorrupt, "hvcC numNals");
    }
    i += 2;
    for (uint16_t n = 0; n < numNals; ++n) {
      uint16_t len = 0;
      if (!ReadU16(hvcc.data(), hvcc.size(), i, &len)) {
        return Status::Fail(kErrFileCorrupt, "hvcC nal len");
      }
      i += 2;
      if (i + len > hvcc.size()) {
        return Status::Fail(kErrFileCorrupt, "hvcC nal");
      }
      std::vector<uint8_t> nal(hvcc.begin() + static_cast<std::ptrdiff_t>(i),
                               hvcc.begin() + static_cast<std::ptrdiff_t>(i + len));
      i += len;
      if (nalType == 32) {
        vps->push_back(std::move(nal));
      } else if (nalType == 33) {
        sps->push_back(std::move(nal));
      } else if (nalType == 34) {
        pps->push_back(std::move(nal));
      }
    }
  }
  return Status::Ok();
}

namespace {

void AppendStartCoded(const std::vector<uint8_t>& nal, std::vector<uint8_t>* out) {
  static const uint8_t kSc[] = {0, 0, 0, 1};
  out->insert(out->end(), kSc, kSc + 4);
  out->insert(out->end(), nal.begin(), nal.end());
}

}  // namespace

Status BitstreamUtil::MakeAnnexBCsd(VideoCodec codec,
                                    const std::vector<uint8_t>& config,
                                    AnnexBCsd* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "MakeAnnexBCsd");
  }
  out->csd0.clear();
  out->csd1.clear();
  if (config.empty()) {
    return Status::Fail(kErrInvalidArgument, "empty codec config");
  }
  if (codec == VideoCodec::Vp9) {
    return Status::Fail(kErrInvalidArgument, "vp9 has no annex-b csd");
  }
  if (codec == VideoCodec::Hevc) {
    std::vector<std::vector<uint8_t>> vps, sps, pps;
    auto st = ExtractHevcParameterSets(config, &vps, &sps, &pps);
    if (!st.ok || (vps.empty() && sps.empty())) {
      out->csd0 = config;
      return Status::Ok();
    }
    for (const auto& n : vps) AppendStartCoded(n, &out->csd0);
    for (const auto& n : sps) AppendStartCoded(n, &out->csd0);
    for (const auto& n : pps) AppendStartCoded(n, &out->csd0);
    return Status::Ok();
  }
  std::vector<std::vector<uint8_t>> sps, pps;
  auto st = ExtractH264ParameterSets(config, &sps, &pps);
  if (!st.ok || sps.empty()) {
    out->csd0 = config;
    return Status::Ok();
  }
  AppendStartCoded(sps[0], &out->csd0);
  if (!pps.empty()) {
    AppendStartCoded(pps[0], &out->csd1);
  }
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
