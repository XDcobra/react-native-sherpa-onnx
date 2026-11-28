#pragma once

#include <cstdint>
#include <vector>

#include "compose/ColorStage.h"
#include "compose/EncodePipeline.h"
#include "encode/EncoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The output for encoders that take NV12 buffers (`EncoderInput::Buffers`):
 * the bundled libvpx VP9 encoder everywhere, and MediaCodec on API 24-25,
 * which has no input Surface in the NDK.
 *
 * Each slot owns a Y (R8) and a CbCr (RG8) target. `Record` writes them with
 * `ToOutputPlanes` (our matrix, range and chroma siting) and requests both
 * readbacks, which the GLES backend records into pixel pack buffers and the
 * Metal backend into a blit to a shared buffer; they run with the frame's
 * submission. `Pump` maps the oldest slot only once its fence completed and
 * feeds the encoder, so with 2-3 slots the copy of frame N overlaps the GPU
 * work of N + 1 instead of stalling the pipeline (`glReadPixels` into client
 * memory would). 8-bit only.
 */
class ReadbackSink final : public OutputSink {
 public:
  /** `slots` 2-3: PBOs in flight. `output` gives the planes' matrix, range and siting. */
  ReadbackSink(EncoderBackend* encoder, const OutputColor& output, int width, int height,
               int slots = 3);
  ~ReadbackSink() override;

  int depth() const override { return static_cast<int>(slots_.size()); }
  int inFlight() const override { return inFlight_; }
  Status Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) override;
  Status Submitted(FenceValue fence, std::vector<EncodedPacket>* out) override;
  Status Pump(int64_t waitUs, std::vector<EncodedPacket>* out) override;
  Status Finish(std::vector<EncodedPacket>* out) override;

  /** Frames handed to the encoder (tests). */
  int encoded() const { return encoded_; }

 private:
  struct Slot {
    TargetTexture y;
    TargetTexture uv;
    uint32_t readY = 0;
    uint32_t readUv = 0;
    FenceValue fence = 0;
    int64_t ptsUs = 0;
    bool busy = false;
  };
  Status Ensure(Renderer& renderer, Slot* slot);
  Status Deliver(Slot* slot, std::vector<EncodedPacket>* out);

  EncoderBackend* encoder_;
  OutputColor output_;
  int width_;
  int height_;
  Renderer* renderer_ = nullptr;
  std::vector<Slot> slots_;
  /** Ring: the oldest busy slot and the next one to record into. */
  size_t head_ = 0;
  size_t tail_ = 0;
  int inFlight_ = 0;
  int encoded_ = 0;
  std::vector<uint8_t> nv12_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
