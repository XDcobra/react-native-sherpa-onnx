#pragma once

#include <CoreMedia/CoreMedia.h>

#include <deque>
#include <mutex>

#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {

/** Exact microseconds of `t` (rounded, no float round trip); 0 if invalid. */
int64_t MicrosFromCMTime(CMTime t);

class VideoToolboxDecoder : public DecoderBackend {
 public:
  enum class Mode { Hardware, Software };

  VideoToolboxDecoder();
  explicit VideoToolboxDecoder(Mode mode);
  ~VideoToolboxDecoder() override;
  Mode mode() const { return mode_; }
  bool usedHardware() const { return usedHardware_; }
  Status Configure(const VideoTrackInfo& track) override;
  /** Asked for video-range NV12 (see Configure); VideoToolbox rescales a
   *  full-range stream to it, checked on a host VT session. */
  ColorRange OutputRange(const VideoTrackInfo&) const override {
    return ColorRange::Limited;
  }
  /** The 8-bit output of a 10-bit stream: nothing shows that the curve stays. */
  bool KeepsHdrTransfer(const VideoTrackInfo&) const override { return false; }
  Status Submit(const EncodedPacket& packet) override;
  Status Flush() override;
  bool Receive(DecodedRawFrame* out) override;
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override;
  void Close() override;
  int submitCount() const override { return submitCount_; }
  int flushCount() const override { return flushCount_; }
  void PushDecoded(DecodedRawFrame fr);

 private:
  void* session_ = nullptr;  // VTDecompressionSessionRef
  const void* format_ = nullptr;   // CMVideoFormatDescriptionRef
  std::deque<DecodedRawFrame> out_;
  std::mutex outMu_;
  VideoTrackInfo track_;
  int submitCount_ = 0;
  int flushCount_ = 0;
  bool configured_ = false;
  Mode mode_ = Mode::Hardware;
  bool usedHardware_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
