#pragma once

#ifdef HAVE_FFMPEG

#include "encode/EncoderBackend.h"

#include <memory>

struct AVCodec;

namespace sherpa_onnx {
namespace video {

/** Software VP9 encoder registered in the linked FFmpeg, or nullptr when it
 *  was built without libvpx. Looked up by codec id (`AV_CODEC_ID_VP9`), never
 *  by name: FFmpeg registers it as `libvpx-vp9`, not the configure component
 *  name `libvpx_vp9`. Hardware / hybrid VP9 encoders are skipped. */
const AVCodec* FindSoftwareVp9Encoder();

/** Bundled VP9 encoder via FFmpeg (libvpx). Available when FFmpeg was built
 *  with libvpx; see `FindSoftwareVp9Encoder`. */
class FfmpegVideoEncoder : public EncoderBackend {
 public:
  FfmpegVideoEncoder();
  ~FfmpegVideoEncoder() override;
  Status Configure(const VideoTrackInfo& track, int bitrate) override;
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override;
  Status Flush(std::vector<EncodedPacket>* out) override;
  void Close() override;
  std::vector<uint8_t> CodecConfig() const override { return codecConfig_; }

 private:
  Status Drain(std::vector<EncodedPacket>* out);
  void CaptureExtradata();

  struct Impl;
  std::unique_ptr<Impl> impl_;
  VideoTrackInfo track_;
  std::vector<uint8_t> codecConfig_;
  bool configured_ = false;
  int packetCount_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
