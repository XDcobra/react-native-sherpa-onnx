#pragma once

#ifdef __ANDROID__

#include <memory>
#include <vector>

#include "compose/EncodePipeline.h"
#include "compose/ExternalColour.h"
#include "encode/EncoderBackend.h"
#include "platform/android/GlesGpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The compositor's output into a MediaCodec encoder's input Surface (API 26+,
 * G4). The encoder (`EncoderInput::Surface`, configured) owns the window; the
 * sink makes it an EGL window target on the device's context, records
 * `to_output` RGBA into it (pre-compensated when the encoder's probed
 * conversion differs from the declared output, `PlanEncoderCompensation`) and
 * after the submission presents it with the frame's timestamp
 * (`eglPresentationTimeANDROID`, then `eglSwapBuffers`).
 *
 * From the GPU's side a frame is done once presented: the Surface's queue
 * holds it and the codec consumes it on its own. So the depth is 1, and the
 * back-pressure is the swap itself, which blocks while the codec's queue is
 * full. The encoder drains its output on its own thread meanwhile, so that
 * wait always ends. Packets come through `DrainAvailable`.
 */
class SurfaceEncodeSink final : public OutputSink {
 public:
  /** `format`: Rgba8, or Rgb10A2 for a 10-bit (Main10, FEATURE_HdrEditing) encoder. */
  static Result<std::unique_ptr<SurfaceEncodeSink>> Create(GlesGpuDevice* device,
                                                           EncoderBackend* encoder,
                                                           TextureFormat format,
                                                           const AffineMap& compensation);
  ~SurfaceEncodeSink() override;

  int depth() const override { return 1; }
  int inFlight() const override { return recorded_ ? 1 : 0; }
  Status Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) override;
  Status Submitted(FenceValue fence, std::vector<EncodedPacket>* out) override;
  Status Pump(int64_t waitUs, std::vector<EncodedPacket>* out) override;
  Status Finish(std::vector<EncodedPacket>* out) override;

  int width() const { return window_.width; }
  int height() const { return window_.height; }
  /** Milliseconds spent in present (swap back-pressure included). */
  double presentMs() const override { return presentMs_; }

 private:
  SurfaceEncodeSink(GlesGpuDevice* device, EncoderBackend* encoder) : device_(device), encoder_(encoder) {}

  GlesGpuDevice* device_;
  EncoderBackend* encoder_;
  TargetTexture window_;
  AffineMap compensation_;
  bool recorded_ = false;
  int64_t ptsUs_ = 0;
  double presentMs_ = 0;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
