#ifdef __ANDROID__

#include "platform/android/SurfaceEncodeSink.h"

#include <chrono>

namespace sherpa_onnx {
namespace video {
namespace compose {

Result<std::unique_ptr<SurfaceEncodeSink>> SurfaceEncodeSink::Create(
    GlesGpuDevice* device, EncoderBackend* encoder, TextureFormat format,
    const AffineMap& compensation) {
  Result<std::unique_ptr<SurfaceEncodeSink>> r;
  if (device == nullptr || encoder == nullptr || encoder->inputMode() != EncoderInput::Surface ||
      encoder->inputWindow() == nullptr) {
    r.status = Status::Fail(kErrEncodeFailed, "the encoder has no input Surface");
    return r;
  }
  auto* window = static_cast<ANativeWindow*>(encoder->inputWindow());
  auto t = device->CreateWindowTarget(window, format);
  if (!t.ok()) {
    r.status = t.status;
    return r;
  }
  std::unique_ptr<SurfaceEncodeSink> sink(new SurfaceEncodeSink(device, encoder));
  sink->window_.target = t.value;
  sink->window_.format = format;
  sink->window_.width = ANativeWindow_getWidth(window);
  sink->window_.height = ANativeWindow_getHeight(window);
  sink->compensation_ = compensation;
  r.value = std::move(sink);
  return r;
}

SurfaceEncodeSink::~SurfaceEncodeSink() {
  if (window_.target != 0) {
    device_->ReleaseRenderTarget(window_.target);
  }
}

Status SurfaceEncodeSink::Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) {
  if (recorded_) {
    return Status::Fail(kErrComposeInternal, "surface sink: previous frame not presented");
  }
  Status st = renderer.ToOutputRgba(canvas, compensation_.m, compensation_.bias, window_);
  if (!st.ok) {
    return st;
  }
  recorded_ = true;
  ptsUs_ = ptsUs;
  return Status::Ok();
}

Status SurfaceEncodeSink::Submitted(FenceValue fence, std::vector<EncodedPacket>* out) {
  (void)fence;
  if (!recorded_) {
    return Status::Fail(kErrComposeInternal, "surface sink: nothing recorded");
  }
  const auto t0 = std::chrono::steady_clock::now();
  Status st = device_->PresentWindow(window_.target, ptsUs_ * 1000);
  presentMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                    .count();
  recorded_ = false;
  if (!st.ok) {
    return st;
  }
  return encoder_->DrainAvailable(out);
}

Status SurfaceEncodeSink::Pump(int64_t waitUs, std::vector<EncodedPacket>* out) {
  (void)waitUs;
  return encoder_->DrainAvailable(out);
}

Status SurfaceEncodeSink::Finish(std::vector<EncodedPacket>* out) {
  return encoder_->Flush(out);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
