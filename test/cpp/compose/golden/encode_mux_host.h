#pragma once
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * Writes encoder packets as a file: mp4 (H.264 avcC / HEVC hvc1 with the
 * encoder's config record, `colr` from `color`) or webm (VP9).
 */
Status MuxForTest(const std::string& path, const std::string& codec, int w, int h,
                  const ColorDescription& color, const std::vector<uint8_t>& config,
                  const std::vector<EncodedPacket>& pkts);

}  // namespace video
}  // namespace sherpa_onnx
