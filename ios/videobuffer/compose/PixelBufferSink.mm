#import "PixelBufferSink.h"

#import <CoreVideo/CoreVideo.h>

#include <deque>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {

struct PixelBufferSink::Impl {
  GpuDevice* device;
  EncoderBackend* encoder;
  OutputColor output;
  int width;
  int height;
  int slots;
  struct Frame {
    CVPixelBufferRef buffer = nullptr;
    TargetTexture y;
    TargetTexture uv;
    FenceValue fence = 0;
    int64_t ptsUs = 0;
  };
  std::deque<Frame> frames;

  void Release(Frame* f) {
    for (TargetTexture* t : {&f->y, &f->uv}) {
      if (t->target != 0) device->ReleaseRenderTarget(t->target);
      if (t->texture != 0) device->ReleaseTexture(t->texture);
      *t = {};
    }
    if (f->buffer != nullptr) {
      CVPixelBufferRelease(f->buffer);
      f->buffer = nullptr;
    }
  }
};

PixelBufferSink::PixelBufferSink(GpuDevice* device, EncoderBackend* encoder,
                                 const OutputColor& output, int width, int height, int slots)
    : impl_(new Impl{device, encoder, output, width, height, std::max(1, slots), {}}) {}

PixelBufferSink::~PixelBufferSink() {
  for (auto& f : impl_->frames) {
    if (f.fence != 0) (void)impl_->device->Wait(f.fence, 5'000'000);
    impl_->Release(&f);
  }
}

int PixelBufferSink::depth() const { return impl_->slots; }
int PixelBufferSink::inFlight() const { return static_cast<int>(impl_->frames.size()); }

Status PixelBufferSink::Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) {
  Impl& m = *impl_;
  if (inFlight() >= m.slots) {
    return Status::Fail(kErrInvalidState, "pixel buffer sink full");
  }
  auto pool = static_cast<CVPixelBufferPoolRef>(m.encoder->pixelBufferPool());
  if (pool == nullptr) {
    return Status::Fail(kErrInvalidState, "the encoder has no pixel buffer pool");
  }
  Impl::Frame f;
  f.ptsUs = ptsUs;
  if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &f.buffer) != kCVReturnSuccess ||
      f.buffer == nullptr) {
    return Status::Fail(kErrEncodeFailed, "CVPixelBufferPoolCreatePixelBuffer");
  }
  const bool ten = m.output.bitDepth > 8;
  Status st = Status::Ok();
  for (int plane = 0; plane < 2 && st.ok; ++plane) {
    ExternalImageDesc d;
    d.platformImage = f.buffer;
    d.plane = plane;
    d.format = plane == 0 ? (ten ? TextureFormat::R16 : TextureFormat::R8)
                          : (ten ? TextureFormat::Rg16 : TextureFormat::Rg8);
    auto tex = m.device->ImportExternal(d);
    if (!tex.ok()) {
      st = tex.status;
      break;
    }
    auto rt = m.device->CreateRenderTarget(tex.value);
    TargetTexture& t = plane == 0 ? f.y : f.uv;
    t.texture = tex.value;
    if (!rt.ok()) {
      st = rt.status;
      break;
    }
    t.target = rt.value;
    t.format = d.format;
    t.width = plane == 0 ? m.width : (m.width + 1) / 2;
    t.height = plane == 0 ? m.height : (m.height + 1) / 2;
  }
  if (st.ok) st = renderer.ToOutputPlanes(canvas, m.output, f.y, f.uv);
  if (!st.ok) {
    m.Release(&f);
    return st;
  }
  m.frames.push_back(f);
  return Status::Ok();
}

Status PixelBufferSink::Submitted(FenceValue fence, std::vector<EncodedPacket>* out) {
  (void)out;
  if (impl_->frames.empty() || impl_->frames.back().fence != 0) {
    return Status::Fail(kErrInvalidState, "submitted without a recorded frame");
  }
  impl_->frames.back().fence = fence;
  return Status::Ok();
}

Status PixelBufferSink::Pump(int64_t waitUs, std::vector<EncodedPacket>* out) {
  Impl& m = *impl_;
  bool waited = false;
  while (!m.frames.empty()) {
    Impl::Frame& f = m.frames.front();
    if (f.fence == 0) break;
    if (!skipFence_ && !m.device->IsComplete(f.fence)) {
      if (waitUs <= 0 || waited) break;
      Status st = m.device->Wait(f.fence, waitUs);
      waited = true;
      if (!st.ok) return st;
    }
    // The GPU is done with the buffer: the textures go, the buffer to VT.
    CVPixelBufferRef pb = f.buffer;
    CVPixelBufferRetain(pb);
    const int64_t pts = f.ptsUs;
    m.Release(&f);
    m.frames.pop_front();
    Status st = m.encoder->EncodePixelBuffer(pb, pts, out);
    CVPixelBufferRelease(pb);
    if (!st.ok) return st;
  }
  return m.encoder->DrainAvailable(out);
}

Status PixelBufferSink::Finish(std::vector<EncodedPacket>* out) {
  while (!impl_->frames.empty()) {
    const size_t before = impl_->frames.size();
    Status st = Pump(5'000'000, out);
    if (!st.ok) return st;
    if (impl_->frames.size() == before) {
      return Status::Fail(kErrInvalidState, "pixel buffer sink: a frame was never submitted");
    }
  }
  return impl_->encoder->Flush(out);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
