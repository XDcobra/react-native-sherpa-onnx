#pragma once

#include <string>
#include <vector>

namespace sherpa_onnx {
namespace codec {

/**
 * Profiles a platform decoder lists, in one numbering: the Android
 * `MediaCodecInfo.CodecProfileLevel` constants (`AVCProfileHigh10` = 0x10,
 * `HEVCProfileMain10` = 2, `VP9Profile2` = 4, ...). Kotlin reads them from
 * `CodecCapabilities.profileLevels`; nothing else in the SDK uses another
 * numbering for decoder profiles.
 *
 * The highest luma bit depth of a 4:2:0 stream that a decoder listing
 * `profiles` for `codec` ("h264", "hevc", "vp9") decodes: 10 when a 10-bit
 * 4:2:0 profile is listed (AVC High 10, HEVC Main 10 / Main 10 HDR10 /
 * HDR10+, VP9 Profile 2 / 2 HDR / 2 HDR10+), else 8. An empty list is 8, the
 * assumption the SDK always made.
 */
int MaxBitDepthForProfiles(const std::string& codec, const std::vector<int>& profiles);

}  // namespace codec
}  // namespace sherpa_onnx
