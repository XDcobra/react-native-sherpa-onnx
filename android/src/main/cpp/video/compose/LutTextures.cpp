#include "compose/LutTextures.h"

#include <cstdint>

#include "compose/HalfFloat.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

/** RGB floats -> RGBA halves (alpha 1); `rounded` gets the values as stored. */
std::vector<uint16_t> ToHalfRgba(const std::vector<float>& rgb, size_t entries, size_t padded,
                                 std::vector<float>* rounded) {
  std::vector<uint16_t> out(padded * 4, 0);
  rounded->resize(entries * 3);
  for (size_t i = 0; i < entries; ++i) {
    for (int c = 0; c < 3; ++c) {
      const uint16_t h = FloatToHalf(rgb[i * 3 + c]);
      out[i * 4 + c] = h;
      (*rounded)[i * 3 + c] = HalfToFloat(h);
    }
    out[i * 4 + 3] = FloatToHalf(1.0f);
  }
  return out;
}

}  // namespace

ColorOps::Lut UploadedLut::LookOf(double strength, LutInputSpace space) const {
  ColorOps::Lut l;
  l.enabled = true;
  l.texture3d = texture3d;
  l.size3d = size3d;
  l.texture1d = texture1d;
  l.size1d = size1d;
  l.strength = strength;
  l.inputSpace = space;
  for (int c = 0; c < 3; ++c) {
    l.domain3dMin[c] = domain3dMin[c];
    l.domain3dMax[c] = domain3dMax[c];
    l.domain1dMin[c] = domain1dMin[c];
    l.domain1dMax[c] = domain1dMax[c];
  }
  l.data3d = data3d.empty() ? nullptr : data3d.data();
  l.data1d = data1d.empty() ? nullptr : data1d.data();
  return l;
}

Result<const UploadedLut*> LutTextures::Load(const std::string& path) {
  Result<const UploadedLut*> r;
  CubeLut lut;
  r.status = LoadCubeLutFile(path, &lut);
  if (!r.status.ok) return r;
  return Upload(lut);
}

Result<const UploadedLut*> LutTextures::Upload(const CubeLut& lut) {
  Result<const UploadedLut*> r;
  if (device_ == nullptr) {
    r.status = Status::Fail(kErrGpuUnavailable, "lut: no GPU device");
    return r;
  }
  auto u = std::make_unique<UploadedLut>();
  u->domain3dMin = lut.domain3dMin;
  u->domain3dMax = lut.domain3dMax;
  u->domain1dMin = lut.domain1dMin;
  u->domain1dMax = lut.domain1dMax;
  auto fail = [&](const Status& st) {
    if (u->texture3d != 0) device_->ReleaseTexture(u->texture3d);
    if (u->texture1d != 0) device_->ReleaseTexture(u->texture1d);
    r.status = st;
    return r;
  };
  if (lut.size3d >= 2) {
    const size_t n = static_cast<size_t>(lut.size3d);
    const std::vector<uint16_t> px = ToHalfRgba(lut.data3d, n * n * n, n * n * n, &u->data3d);
    TextureDesc d;
    d.type = TextureType::Lut3D;
    d.format = TextureFormat::Rgba16F;
    d.width = d.height = d.depth = lut.size3d;
    d.linearFilter = false;
    auto t = device_->CreateTexture(d);
    if (!t.ok()) return fail(t.status);
    u->texture3d = t.value;
    TextureUpload up;
    up.data = px.data();
    up.stride = n * 8;
    up.width = up.height = up.depth = lut.size3d;
    Status st = device_->UploadTexture(t.value, up);
    if (!st.ok) return fail(st);
    u->size3d = lut.size3d;
  }
  if (lut.size1d >= 2) {
    const size_t n = static_cast<size_t>(lut.size1d);
    const int w = kLut1dRowWidth;
    const int h = static_cast<int>((n + w - 1) / w);
    const std::vector<uint16_t> px =
        ToHalfRgba(lut.data1d, n, static_cast<size_t>(w) * h, &u->data1d);
    TextureDesc d;
    d.type = TextureType::Tex2D;
    d.format = TextureFormat::Rgba16F;
    d.width = w;
    d.height = h;
    d.linearFilter = false;
    auto t = device_->CreateTexture(d);
    if (!t.ok()) return fail(t.status);
    u->texture1d = t.value;
    TextureUpload up;
    up.data = px.data();
    up.stride = static_cast<size_t>(w) * 8;
    up.width = w;
    up.height = h;
    Status st = device_->UploadTexture(t.value, up);
    if (!st.ok) return fail(st);
    u->size1d = lut.size1d;
  }
  luts_.push_back(std::move(u));
  r.value = luts_.back().get();
  return r;
}

void LutTextures::Release() {
  if (device_ != nullptr) {
    for (auto& u : luts_) {
      if (u->texture3d != 0) device_->ReleaseTexture(u->texture3d);
      if (u->texture1d != 0) device_->ReleaseTexture(u->texture1d);
    }
  }
  luts_.clear();
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
