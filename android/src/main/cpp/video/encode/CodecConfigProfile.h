#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sherpa_onnx {
namespace video {

/**
 * `general_profile_idc` of an HEVC codec config: 1 Main, 2 Main10, 3 Main
 * Still, 4 range extensions; -1 when none is found. Takes the Annex-B
 * parameter sets a MediaCodec encoder hands over (the SPS, NAL type 33) and an
 * `hvcC` record (VideoToolbox, muxers).
 *
 * Why it exists: a codec's output format can claim a profile its stream does
 * not have. A MediaTek HEVC encoder asked for Main10 reported `profile` 2 and
 * wrote Main from 8-bit input (NV12 buffers, an RGBA1010102 Surface), so a
 * 10-bit output is checked against the parameter sets themselves, before the
 * muxer header is written.
 */
inline int HevcProfileIdcFromConfig(const std::vector<uint8_t>& c) {
  if (c.size() >= 23 && c[0] == 1) {
    // hvcC: configurationVersion 1, then profile_space(2) tier(1) profile_idc(5).
    return c[1] & 0x1f;
  }
  for (size_t i = 0; i + 6 < c.size(); ++i) {
    if (c[i] != 0 || c[i + 1] != 0 || c[i + 2] != 1) continue;
    const int type = (c[i + 3] >> 1) & 0x3f;
    if (type == 33) {
      // 2-byte NAL header, then vps_id(4) max_sub_layers(3) nesting(1), then
      // profile_space(2) tier(1) profile_idc(5). No emulation prevention can
      // sit in the first two payload bytes (the header is 0x42 0x01).
      return c[i + 6] & 0x1f;
    }
  }
  return -1;
}

/** True when an HEVC config's profile carries 10-bit samples (Main10 or range extensions). */
inline bool HevcConfigIsTenBit(const std::vector<uint8_t>& c) {
  const int p = HevcProfileIdcFromConfig(c);
  return p == 2 || p == 4;
}

}  // namespace video
}  // namespace sherpa_onnx
