#include "peaks/PeaksRaster.h"

#include <algorithm>
#include <cmath>

#include "image/ImageRegistry.h"
#include "image/ImageTypes.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

namespace {

void FillRows(std::vector<uint8_t>* px, int width, int x, int y0, int y1,
              const uint8_t* rgb) {
  for (int y = y0; y <= y1; ++y) {
    uint8_t* p = px->data() + (static_cast<size_t>(y) * width + x) * 3;
    p[0] = rgb[0];
    p[1] = rgb[1];
    p[2] = rgb[2];
  }
}

}  // namespace

std::vector<uint8_t> RasterizeImage(const PeaksData& d, const RasterOptions& o, int image) {
  const int w = o.width;
  const int h = o.height;
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 3);
  for (size_t i = 0; i < px.size(); i += 3) {
    px[i] = o.background[0];
    px[i + 1] = o.background[1];
    px[i + 2] = o.background[2];
  }
  const int64_t total = d.bucketCount();
  const int64_t n = o.bucketsPerImage;
  const int64_t first = o.fromBucket + static_cast<int64_t>(image) * n;
  const int lanes = std::max(d.channels, 1);
  const int laneH = h / lanes;
  if (laneH < 1 || n < 1) return px;
  const int stride = d.channels * 2;
  for (int x = 0; x < w; ++x) {
    const int64_t a = first + (static_cast<int64_t>(x) * n) / w;
    int64_t b = first + (static_cast<int64_t>(x + 1) * n) / w;
    if (b <= a) b = a + 1;
    if (a >= total) break;
    b = std::min(b, total);
    for (int lane = 0; lane < lanes; ++lane) {
      float lo = 0.f;
      float hi = 0.f;
      bool any = false;
      for (int64_t k = a; k < b; ++k) {
        const float* p = d.data.data() + k * stride + lane * 2;
        lo = any ? std::min(lo, p[0]) : p[0];
        hi = any ? std::max(hi, p[1]) : p[1];
        any = true;
      }
      const int top = lane * laneH;
      const float mid = static_cast<float>(top) + static_cast<float>(laneH) * 0.5f;
      const float half = static_cast<float>(laneH) * 0.5f * o.gain;
      int y0 = static_cast<int>(std::floor(mid - std::max(hi, 0.f) * half));
      int y1 = static_cast<int>(std::ceil(mid - std::min(lo, 0.f) * half)) - 1;
      const int mi = static_cast<int>(mid);
      y0 = std::clamp(y0, top, top + laneH - 1);
      y1 = std::clamp(std::max(y1, y0), top, top + laneH - 1);
      if (y1 < y0) y1 = y0;
      // A flat line stays visible at the lane's middle.
      if (y0 == y1) y0 = y1 = std::clamp(mi, top, top + laneH - 1);
      FillRows(&px, w, x, y0, y1, o.wave);
    }
  }
  return px;
}

Status RasterizePeaks(const PeaksData& data, const RasterOptions& o, std::string* imageBufferId) {
  if (o.width < 1 || o.height < 1 || o.images < 1 || o.bucketsPerImage < 1 ||
      o.fromBucket < 0 || o.gain <= 0.f || o.images > 4096 ||
      static_cast<int64_t>(o.width) * o.height * o.images > (int64_t{1} << 28) / 3) {
    return Status::Fail(kErrPeaksInvalid, "peaks image: size, count or bucket range");
  }
  if (data.channels < 1 || o.height / data.channels < 1) {
    return Status::Fail(kErrPeaksInvalid, "peaks image: height too small for the channels");
  }
  auto& reg = image::ImageRegistry::Instance();
  const std::string id = reg.CreateEmpty();
  for (int i = 0; i < o.images; ++i) {
    image::RgbFrame f;
    f.width = o.width;
    f.height = o.height;
    f.rgb = RasterizeImage(data, o, i);
    if (!reg.AppendRgbFrame(id, std::move(f), image::ImageThresholdPathType::HeapOrigin)) {
      reg.Release(id);
      return Status::Fail(kErrPeaksSource, "peaks image: append frame");
    }
  }
  *imageBufferId = id;
  return Status::Ok();
}

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
