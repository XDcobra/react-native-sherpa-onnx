#include "compose/FrameUpload.h"

#include <string>

#include "compose/CanvasFormat.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

struct FrameUploader::State {
  std::vector<Pair> pairs;
};

namespace {
/** Free pairs kept for reuse beyond the ones in flight. */
constexpr size_t kMaxFree = 4;
}  // namespace

FrameUploader::FrameUploader(GpuDevice* device)
    : device_(device), state_(std::make_shared<State>()) {}

FrameUploader::~FrameUploader() {
  for (auto& p : state_->pairs) {
    device_->ReleaseTexture(p.y);
    device_->ReleaseTexture(p.uv);
  }
  state_->pairs.clear();
}

size_t FrameUploader::pooled() const {
  size_t n = 0;
  for (const auto& p : state_->pairs) n += p.used ? 0 : 1;
  return n;
}

size_t FrameUploader::inUse() const { return state_->pairs.size() - pooled(); }

Result<FrameBinding> FrameUploader::Upload(const DecodedRawFrame& frame,
                                           const YuvEncoding& encoding) {
  Result<FrameBinding> r;
  const int w = frame.view.width;
  const int h = frame.view.height;
  if (frame.view.y.data == nullptr || frame.view.uv.data == nullptr || w <= 0 || h <= 0) {
    r.status = Status::Fail(kErrInvalidArgument, "upload: frame without planes");
    return r;
  }
  TextureFormat luma, chroma;
  r.status = SelectPlaneFormats(device_->caps(), frame.bitDepth, &luma, &chroma);
  if (!r.ok()) return r;

  // A free pair of the same size and format, else a new one.
  auto& pairs = state_->pairs;
  int index = -1;
  for (size_t i = 0; i < pairs.size(); ++i) {
    const Pair& p = pairs[i];
    if (!p.used && p.width == w && p.height == h && p.luma == luma) {
      index = static_cast<int>(i);
      break;
    }
  }
  if (index < 0) {
    // Drop free pairs of other sizes once the pool is full.
    size_t free = pooled();
    for (size_t i = pairs.size(); i-- > 0 && free >= kMaxFree;) {
      if (!pairs[i].used) {
        device_->ReleaseTexture(pairs[i].y);
        device_->ReleaseTexture(pairs[i].uv);
        pairs.erase(pairs.begin() + static_cast<long>(i));
        --free;
      }
    }
    Pair p;
    p.width = w;
    p.height = h;
    p.luma = luma;
    TextureDesc d;
    d.format = luma;
    d.width = w;
    d.height = h;
    auto y = device_->CreateTexture(d);
    if (!y.ok()) {
      r.status = y.status;
      return r;
    }
    d.format = chroma;
    d.width = (w + 1) / 2;
    d.height = (h + 1) / 2;
    auto uv = device_->CreateTexture(d);
    if (!uv.ok()) {
      device_->ReleaseTexture(y.value);
      r.status = uv.status;
      return r;
    }
    p.y = y.value;
    p.uv = uv.value;
    pairs.push_back(p);
    index = static_cast<int>(pairs.size()) - 1;
  }
  Pair& p = pairs[static_cast<size_t>(index)];
  TextureUpload u;
  u.data = frame.view.y.data;
  u.stride = static_cast<size_t>(frame.view.y.stride);
  u.width = w;
  u.height = h;
  r.status = device_->UploadTexture(p.y, u);
  if (!r.ok()) return r;
  u.data = frame.view.uv.data;
  u.stride = static_cast<size_t>(frame.view.uv.stride);
  u.width = (w + 1) / 2;
  u.height = (h + 1) / 2;
  r.status = device_->UploadTexture(p.uv, u);
  if (!r.ok()) return r;
  p.used = true;

  FrameBinding& b = r.value;
  b.planes[0] = p.y;
  b.planes[1] = p.uv;
  b.planeCount = 2;
  b.integerPlanes = luma == TextureFormat::R16Uint;
  b.encoding = encoding;
  b.bitDepth = frame.bitDepth;
  b.layout = frame.bitDepth > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  // The lease hands the pair back to the pool (by texture id: the vector may
  // have moved since).
  std::weak_ptr<State> weak = state_;
  const uint32_t yTex = p.y;
  b.lease = std::shared_ptr<void>(nullptr, [weak, yTex](void*) {
    if (auto s = weak.lock()) {
      for (auto& q : s->pairs) {
        if (q.y == yTex) q.used = false;
      }
    }
  });
  return r;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
