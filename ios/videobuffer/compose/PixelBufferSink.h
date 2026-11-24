#pragma once
// The compositor's output into a VideoToolbox session's pixel buffer pool
// (G4). Plain C++ header; the Objective-C++ stays in PixelBufferSink.mm.

#include <memory>

#include "compose/ColorStage.h"
#include "compose/EncodePipeline.h"
#include "encode/EncoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * For an encoder in `EncoderInput::PixelBufferPool` (VideoToolbox), on the
 * Metal device. Per frame `Record`:
 *  1. asks the encoder for its current pool (never cached: VideoToolbox may
 *     replace it) and takes a buffer from it (420v / 420f, x420 / xf20);
 *  2. wraps both planes through the device's `CVMetalTextureCache` as render
 *     targets (R8 / RG8, R16 / RG16) and writes them with `ToOutputPlanes`:
 *     our matrix, range and chroma siting, MSB-aligned for 10-bit (G0: as fast
 *     as or faster than a BGRA pool that VideoToolbox converts itself).
 * The buffer goes to VideoToolbox only once its submission's fence completed
 * (`Pump`), so the encoder never reads a half-rendered frame, and the export
 * thread never waits for the GPU while slots are free: up to `depth` frames
 * are between the GPU and VideoToolbox.
 */
class PixelBufferSink final : public OutputSink {
 public:
  PixelBufferSink(GpuDevice* device, EncoderBackend* encoder, const OutputColor& output,
                  int width, int height, int slots = 3);
  ~PixelBufferSink() override;

  int depth() const override;
  int inFlight() const override;
  Status Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) override;
  Status Submitted(FenceValue fence, std::vector<EncodedPacket>* out) override;
  Status Pump(int64_t waitUs, std::vector<EncodedPacket>* out) override;
  Status Finish(std::vector<EncodedPacket>* out) override;

  /** Tests only: hand buffers over without waiting for their fence (a red run). */
  void SetSkipFenceForTest(bool skip) { skipFence_ = skip; }

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  bool skipFence_ = false;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
