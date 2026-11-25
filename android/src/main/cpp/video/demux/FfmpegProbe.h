#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "VideoTypes.h"
#include "demux/StreamHdr.h"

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
  /** E25: bits per luma sample, HDR metadata, Dolby Vision, log curve. */
  int bitDepth = 8;
  HdrStaticInfo hdr;
  DolbyVisionConfig dolbyVision;
  StreamLogCurve log = StreamLogCurve::None;
};

/**
 * Where the demuxer and the probe read the same facts from a stream (defined
 * in `FfmpegDemuxer.cpp`, FFmpeg builds only): the clockwise rotation a player
 * applies (0, 90, 180, 270; a container's rotate=90 is 270 here, plan section
 * 2) and the declared colour (ITU-T H.273 codes; range 1 limited, 2 full).
 */
int StreamDisplayRotationDegrees(AVStream* st);
ColorDescription StreamColorDescription(const AVCodecParameters* par);
/** Bits per luma sample (codec parameters, else the hvcC / avcC record). */
int StreamCodedBitDepth(const AVCodecParameters* par);

/**
 * E25 detection beyond the H.273 tags: the HDR static metadata (container side
 * data, else the HEVC SEI in the configuration record), the Dolby Vision
 * configuration record, Apple's log curve (mp4 / mov sample entry atom, read
 * through `pread`), and the colour the HEVC VUI declares when the container
 * leaves a field unspecified (`vui`; all unspecified when not read).
 */
struct StreamColourExtras {
  HdrStaticInfo hdr;
  DolbyVisionConfig dolbyVision;
  StreamLogCurve log = StreamLogCurve::None;
  ColorDescription vui;
};
void ReadStreamColourExtras(AVStream* st, const PreadFn& pread, int64_t fileSize, bool isMov,
                            StreamColourExtras* out);
void ApplyStreamColourExtras(const StreamColourExtras& extras, ColorDescription* color,
                             HdrStaticInfo* hdr, DolbyVisionConfig* dv, StreamLogCurve* log);

/** Content sniff only: no sample index, no VideoBuffer, no HW decode. */
Status ProbeVideoFile(const std::string& path, VideoFileProbe* out);

/**
 * E25: how the compositor reads the probed stream ("sdr", "hlg", "pq",
 * "appleLog", "log", "unknown"), and the colour extras as one JSON object for
 * the bridges (`curve`, `bitDepth`, `dolbyVision`, `masteringDisplay`,
 * `contentLight`), so both platforms report the same.
 */
const char* ProbeColourCurve(const VideoFileProbe& probe);
std::string ProbeColourJson(const VideoFileProbe& probe);

}  // namespace video
}  // namespace sherpa_onnx
