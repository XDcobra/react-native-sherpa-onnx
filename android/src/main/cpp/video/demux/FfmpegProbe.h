#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "VideoTypes.h"

struct AVStream;
struct AVCodecParameters;

namespace sherpa_onnx {
namespace video {

struct VideoFileProbe {
  std::string inputFormatName;
  std::string codecName;
  int codedWidth = 0;
  int codedHeight = 0;
  int64_t durationUs = 0;
  bool durationExact = false;
  std::optional<std::string> audioCodecName;
  /** Upright size (after the rotation), the clockwise rotation, and the declared colour. */
  int displayWidth = 0;
  int displayHeight = 0;
  int rotation = 0;
  ColorDescription color;
};

/**
 * Where the demuxer and the probe read the same facts from a stream (defined
 * in `FfmpegDemuxer.cpp`, FFmpeg builds only): the clockwise rotation a player
 * applies (0, 90, 180, 270; a container's rotate=90 is 270 here, plan section
 * 2) and the declared colour (ITU-T H.273 codes; range 1 limited, 2 full).
 */
int StreamDisplayRotationDegrees(AVStream* st);
ColorDescription StreamColorDescription(const AVCodecParameters* par);

/** Content sniff only: no sample index, no VideoBuffer, no HW decode. */
Status ProbeVideoFile(const std::string& path, VideoFileProbe* out);

}  // namespace video
}  // namespace sherpa_onnx
