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
  /**
   * GPU input mode (G3), set before `Configure`: the session hands out its
   * IOSurface-backed, Metal-compatible pixel buffers without a copy
   * (`DecodedRawFrame::gpuImage` holds the retained `CVPixelBufferRef`), in
   * the stream's own range and bit depth: 420v / 420f for 8-bit, x420 / xf20
   * (MSB-aligned 10-bit) for 10-bit. The CPU mode (default) is unchanged.
   */
  void SetGpuOutput(bool on) { gpuOutput_ = on; }
  bool gpuOutput() const { return gpuOutput_; }

  Status Configure(const VideoTrackInfo& track) override;
  /** CPU mode: asked for video-range NV12 (see Configure); VideoToolbox
   *  rescales a full-range stream to it, checked on a host VT session. GPU
   *  mode: the stream's range. */
  ColorRange OutputRange(const VideoTrackInfo& track) const override {
    return gpuOutput_ ? track.range : ColorRange::Limited;
  }
  /** CPU mode: the 8-bit output of a 10-bit stream, nothing shows that the
   *  curve stays. GPU mode keeps 10 bits. */
  bool KeepsHdrTransfer(const VideoTrackInfo&) const override { return gpuOutput_; }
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
  bool gpuOutput_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
