#pragma once

#ifdef HAVE_FFMPEG

#include "decode/DecoderBackend.h"

#include <deque>
#include <memory>
#include <mutex>

namespace sherpa_onnx {
namespace video {

/** Bundled SW decoder. H.264/HEVC need ffmpeg-vsw; VP9 is in default FFmpeg. */
class FfmpegVideoDecoder : public DecoderBackend {
 public:
  FfmpegVideoDecoder();
  ~FfmpegVideoDecoder() override;
  /**
   * GPU input (G3), set before decoding: 10-bit frames keep 10 bits as P010
   * (16-bit, MSB-aligned Y and interleaved CbCr; `DecodedRawFrame::bitDepth`
   * 10, strides in bytes) for the compositor's plane upload. Off (the
   * default, the CPU path): 10-bit is narrowed to 8-bit NV12 as before.
   */
  void SetKeepHighBitDepth(bool on) { keepHighBitDepth_ = on; }
  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& packet) override;
  Status Flush() override;
  Status SignalEnd() override;
  bool Receive(DecodedRawFrame* out) override;
  void Close() override;
  int submitCount() const override { return submitCount_; }
  int flushCount() const override { return flushCount_; }

 private:
  Status DrainReceived(int* gotOut);
  struct Impl;
  std::unique_ptr<Impl> impl_;
  int submitCount_ = 0;
  int flushCount_ = 0;
  bool configured_ = false;
  bool keepHighBitDepth_ = false;
  std::mutex outMu_;
  std::deque<DecodedRawFrame> out_;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
