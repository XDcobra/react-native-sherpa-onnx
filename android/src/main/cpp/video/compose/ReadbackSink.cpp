#include "compose/ReadbackSink.h"

#include <algorithm>

namespace sherpa_onnx {
namespace video {
namespace compose {

ReadbackSink::ReadbackSink(EncoderBackend* encoder, const OutputColor& output, int width,
                           int height, int slots)
    : encoder_(encoder), output_(output), width_(width), height_(height) {
  slots_.resize(static_cast<size_t>(std::max(1, slots)));
}

ReadbackSink::~ReadbackSink() {
  if (renderer_ != nullptr) {
    for (auto& s : slots_) {
      renderer_->ReleaseTarget(&s.y);
      renderer_->ReleaseTarget(&s.uv);
    }
  }
}

Status ReadbackSink::Ensure(Renderer& renderer, Slot* slot) {
  renderer_ = &renderer;
  if (slot->y.target != 0) {
    return Status::Ok();
  }
  auto y = renderer.CreateTarget(width_, height_, TextureFormat::R8);
  if (!y.ok()) {
    return y.status;
  }
  slot->y = y.value;
  auto uv = renderer.CreateTarget((width_ + 1) / 2, (height_ + 1) / 2, TextureFormat::Rg8);
  if (!uv.ok()) {
    return uv.status;
  }
  slot->uv = uv.value;
  return Status::Ok();
}

Status ReadbackSink::Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) {
  if (output_.bitDepth != 8) {
    return Status::Fail(kErrCodecUnsupported, "readback output is 8-bit NV12 only");
  }
  if (inFlight_ >= depth()) {
    return Status::Fail(kErrComposeInternal, "readback ring full");
  }
  Slot& s = slots_[tail_];
  Status st = Ensure(renderer, &s);
  if (!st.ok) {
    return st;
  }
  st = renderer.ToOutputPlanes(canvas, output_, s.y, s.uv);
  if (!st.ok) {
    return st;
  }
  auto ry = renderer.device()->RequestReadback(s.y.target, RectI{0, 0, s.y.width, s.y.height});
  if (!ry.ok()) {
    return ry.status;
  }
  auto ruv =
      renderer.device()->RequestReadback(s.uv.target, RectI{0, 0, s.uv.width, s.uv.height});
  if (!ruv.ok()) {
    return ruv.status;
  }
  s.readY = ry.value;
  s.readUv = ruv.value;
  s.ptsUs = ptsUs;
  s.fence = 0;
  s.busy = true;
  tail_ = (tail_ + 1) % slots_.size();
  ++inFlight_;
  return Status::Ok();
}

Status ReadbackSink::Submitted(FenceValue fence, std::vector<EncodedPacket>* out) {
  (void)out;
  const size_t last = (tail_ + slots_.size() - 1) % slots_.size();
  if (!slots_[last].busy || slots_[last].fence != 0) {
    return Status::Fail(kErrComposeInternal, "submitted without a recorded frame");
  }
  slots_[last].fence = fence;
  return Status::Ok();
}

Status ReadbackSink::Deliver(Slot* s, std::vector<EncodedPacket>* out) {
  const int uvW = s->uv.width;
  const int uvH = s->uv.height;
  // NV12 rows: Y at the picture width, CbCr pairs at the same byte width.
  const size_t yBytes = static_cast<size_t>(width_) * height_;
  const size_t uvStride = static_cast<size_t>(uvW) * 2;
  nv12_.resize(yBytes + uvStride * uvH);
  GpuDevice* dev = renderer_->device();
  Status st = dev->ReadPixels(s->readY, nv12_.data(), static_cast<size_t>(width_));
  if (!st.ok) {
    return st;
  }
  st = dev->ReadPixels(s->readUv, nv12_.data() + yBytes, uvStride);
  if (!st.ok) {
    return st;
  }
  s->readY = s->readUv = 0;
  RawFrame f;
  f.ptsUs = s->ptsUs;
  f.nv12.width = width_;
  f.nv12.height = height_;
  f.nv12.y = {nv12_.data(), width_};
  f.nv12.uv = {nv12_.data() + yBytes, static_cast<int>(uvStride)};
  st = encoder_->Encode(f, out);
  s->busy = false;
  s->fence = 0;
  head_ = (head_ + 1) % slots_.size();
  --inFlight_;
  ++encoded_;
  return st;
}

Status ReadbackSink::Pump(int64_t waitUs, std::vector<EncodedPacket>* out) {
  bool waited = false;
  while (inFlight_ > 0) {
    Slot& s = slots_[head_];
    if (s.fence == 0) {
      break;  // recorded, not submitted yet
    }
    GpuDevice* dev = renderer_->device();
    if (!dev->IsComplete(s.fence)) {
      if (waitUs <= 0 || waited) {
        break;
      }
      Status st = dev->Wait(s.fence, waitUs);
      waited = true;
      if (!st.ok) {
        return st;
      }
    }
    if (dev->SubmissionFailed(s.fence)) {
      // The GPU refused the frame (iOS background): its planes hold nothing.
      return Status::Fail(kErrGpuPaused, "the GPU refused the frame (app in the background)");
    }
    Status st = Deliver(&s, out);
    if (!st.ok) {
      return st;
    }
  }
  return encoder_->DrainAvailable(out);
}

Status ReadbackSink::Finish(std::vector<EncodedPacket>* out) {
  while (inFlight_ > 0) {
    const int before = inFlight_;
    Status st = Pump(5'000'000, out);
    if (!st.ok) {
      return st;
    }
    if (inFlight_ == before) {
      return Status::Fail(kErrComposeInternal, "readback ring: a frame was never submitted");
    }
  }
  return encoder_->Flush(out);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
