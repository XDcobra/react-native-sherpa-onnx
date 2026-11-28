#pragma once

#ifdef HAVE_FFMPEG

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "encode/ExportAudio.h"
#include "encode/ExportText.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace sherpa_onnx {
namespace video {

/** What the encoder's samples look like and what the muxer must be given. */
struct SampleFraming {
  /** Framing of the encoder's own samples, which is that of its own config. */
  bool encoderAnnexB = false;
  /** Framing the muxer expects, read from the extradata it is given. */
  bool streamAnnexB = false;
  /** Byte width of the length prefix of length-prefixed samples. */
  int nalLenSize = 4;
  /** HEVC `hvc1`: the parameter sets live in the sample entry only. */
  bool stripHevcParameterSets = false;
};

void ParseAnnexBNals(const uint8_t* data, size_t size, std::vector<std::vector<uint8_t>>* nals);
/** H.264 Annex-B parameter sets as an `avcC` record (unchanged when already one). */
std::vector<uint8_t> MakeAvcc(const std::vector<uint8_t>& csd);
Status ConformPacketToExtradata(EncodedPacket* pkt, const SampleFraming& f);
const char* MuxerName(const std::string& format, VideoCodec codec);
AVCodecID AvCodecIdFor(VideoCodec codec);
bool FormatWantsAac(const std::string& format);

/**
 * Output muxer. The file only counts as an export once Finish() wrote the
 * trailer. Any other exit (error, cancel) writes no trailer and removes the
 * partial file, so a failed export never leaves something that plays like a
 * finished one.
 */
struct AvFmt {
  AVFormatContext* fmt = nullptr;
  bool header = false;
  std::string openedPath;   // set once the output file has been created
  bool finishedOk = false;  // trailer written and file closed

  bool Finish();
  ~AvFmt();
};

Status WriteVideoPacket(AVFormatContext* fmt, AVStream* vs, EncodedPacket pkt,
                        int64_t durationUs, VideoCodec codec, const SampleFraming& framing);

/**
 * The duration written for the video packet shown at `ptsUs`: one frame
 * (`frameDurUs`), but not past the end of the export (`totalUs`, the output
 * duration; 0 = unknown), so the last frame of a composition whose end falls
 * inside a frame of the export's rate (a 60 fps piece last, at 30 fps) does not
 * make the video longer than its sound.
 */
inline int64_t VideoPacketDurationUs(int64_t ptsUs, int64_t frameDurUs, int64_t totalUs) {
  int64_t d = frameDurUs > 0 ? frameDurUs : 33333;
  if (totalUs > 0 && ptsUs < totalUs && ptsUs + d > totalUs) d = totalUs - ptsUs;
  return d > 0 ? d : 1;
}

/** Everything the muxer of one export needs once the encoder's config is known. */
struct ExportMuxSpec {
  std::string outPath;
  std::string format;
  VideoCodec codec = VideoCodec::H264;
  int width = 0;
  int height = 0;
  int bitrate = 0;
  int64_t frameDurUs = 33333;
  int64_t totalUs = 0;
  /** The output colour description: the stream (VUI) and the container (`colr`, `Colour`). */
  ColorDescription color;
  /** E25: bits per sample of the stream; static HDR metadata (`mdcv` / `clli`, Matroska `MasteringMetadata`). */
  int bitDepth = 8;
  HdrStaticInfo hdr;
  /** E25: a Dolby Vision configuration record (`dvvC`) to write; profile -1 = none. */
  DolbyVisionConfig dolbyVision;
  /** The encoder's parameter sets (empty for VP9). */
  std::vector<uint8_t> codecConfig;
  /** The export's sound, or null. */
  ExportPcmSource* pcm = nullptr;
  /** `audioSource` was `pcm`: a missing audio encoder fails the export instead of dropping the sound. */
  bool pcmRequired = false;
  const std::vector<ExportTextTrackSpec>* texts = nullptr;
};

/**
 * The muxer of one export: the video stream with the encoder's config, the
 * sound (`ExportAudioWriter`) and the text tracks, interleaved by the video's
 * decode time. `Open` writes the header; every video packet first writes the
 * sound and cues up to its dts; `Finish` ends both and writes the trailer. A
 * muxer destroyed without `Finish` removes its file.
 */
class ExportMuxer {
 public:
  ExportMuxer() = default;
  ExportMuxer(const ExportMuxer&) = delete;
  ExportMuxer& operator=(const ExportMuxer&) = delete;

  Status Open(const ExportMuxSpec& spec);
  Status WriteVideo(EncodedPacket pkt, std::atomic<bool>* cancel);
  Status Finish(std::atomic<bool>* cancel);

  const char* muxerName() const { return muxer_; }
  /** The latest video pts written. */
  int64_t encodedUs() const { return encodedUs_; }
  bool hasAudio() const { return audio_.open(); }

 private:
  ExportMuxSpec spec_;
  const char* muxer_ = nullptr;
  AvFmt av_;
  AVStream* vs_ = nullptr;
  SampleFraming framing_;
  ExportAudioWriter audio_;
  std::vector<ExportTextTrackWriter> texts_;
  int64_t encodedUs_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
