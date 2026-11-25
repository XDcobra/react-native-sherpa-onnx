#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "audio/AudioTimeline.h"
#include "core/PacketSource.h"
#include "core/Timeline.h"

struct AVCodecParameters;

namespace sherpa_onnx {
namespace video {

/**
 * The colour a video stream describes: the container's tags (`codecpar`), and
 * for H.264 and HEVC the SPS VUI for every field the container left
 * unspecified. MP4 / MOV are opened without a codec probe, so a file without a
 * `colr` box carries its colour only in the parameter sets. The container
 * wins; the VUI fills the rest. Matrix and range are read from this one
 * description. Defined only where FFmpeg is built in.
 */
ColorDescription ReadStreamColour(const AVCodecParameters* par);

class FfmpegDemuxer : public PacketSource {
 public:
  FfmpegDemuxer();
  ~FfmpegDemuxer() override;

  Status Open(const std::string& path);
  void Close();

  const VideoTrackInfo& track() const override { return track_; }
  int64_t sampleCount() const override { return timeline_.frameCount(); }
  bool frameCountExact() const override { return frameCountExact_; }
  IndexState indexState() const override { return indexState_; }
  Status GetSample(int64_t decodeIndex, SampleEntry* out) const override;
  Status ReadPacket(int64_t decodeIndex, EncodedPacket* out) override;

  const Timeline& timeline() const { return timeline_; }
  int64_t bytesReadDuringOpen() const { return openBytes_; }
  bool usesPread() const { return usesPread_; }

  bool hasAudio() const { return audio_.has_value(); }
  const AudioTrackInfo* audioTrack() const {
    return audio_ ? &*audio_ : nullptr;
  }
  const AudioTimeline& audioTimeline() const { return audioTimeline_; }
  Status ReadAudioPacket(int64_t index, EncodedPacket* out);

 private:
  Status BuildIndex();
  /** MOV: index entries are DTS; set each sample's PTS from the ctts box. */
  Status ApplyMovPresentationTimes(const std::vector<int64_t>& dtsTb,
                                   std::vector<SampleEntry>* samples);
  Status BuildAudioIndex();
  Status EnsurePacketIndex();
  Status ScanContainerPackets(std::vector<SampleEntry>* video,
                              std::vector<AudioPacketEntry>* audio);
  Status ReadMovByPread(int64_t decodeIndex, EncodedPacket* out);
  Status ReadMatroska(int64_t decodeIndex, EncodedPacket* out);
  Status ReadAudioMov(int64_t index, EncodedPacket* out);
  Status ReadAudioMatroska(int64_t index, EncodedPacket* out);
  Status EnsureAudioContext();

 public:
  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
  VideoTrackInfo track_;
  Timeline timeline_;
  std::optional<AudioTrackInfo> audio_;
  AudioTimeline audioTimeline_;
  bool frameCountExact_ = true;
  IndexState indexState_ = IndexState::Complete;
  int64_t openBytes_ = 0;
  bool usesPread_ = true;
  /** The timeline came from a scan of every packet, so its sample offsets are
   *  packet positions (Matroska cue offsets point at clusters, not packets). */
  bool packetOffsets_ = false;
  std::string path_;
};

}  // namespace video
}  // namespace sherpa_onnx
