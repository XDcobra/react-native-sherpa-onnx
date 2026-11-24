#include "encode/OverlayCompositor.h"

#include <algorithm>
#include <cmath>

#include "image/decode/vendor/stb_image.h"

namespace sherpa_onnx {
namespace video {

Status LoadOverlayImage(const ExportOverlaySpec& spec, size_t index, int outW, int outH,
                        OverlayImage* out) {
  int iw = 0;
  int ih = 0;
  int comp = 0;
  unsigned char* rgba = stbi_load(spec.imagePath.c_str(), &iw, &ih, &comp, 4);
  if (rgba == nullptr || iw <= 0 || ih <= 0) {
    if (rgba) {
      stbi_image_free(rgba);
    }
    return Status::Fail(kErrInvalidArgument, "overlay " + std::to_string(index) +
                                                 ": cannot decode image " + spec.imagePath);
  }
  // Premultiply before any scaling, so transparent pixels do not bleed their colour.
  const size_t pixels = static_cast<size_t>(iw) * static_cast<size_t>(ih);
  for (size_t i = 0; i < pixels; ++i) {
    uint8_t* px = rgba + i * 4;
    const int a = px[3];
    px[0] = static_cast<uint8_t>((px[0] * a + 127) / 255);
    px[1] = static_cast<uint8_t>((px[1] * a + 127) / 255);
    px[2] = static_cast<uint8_t>((px[2] * a + 127) / 255);
  }
  const int bw = std::max(1, static_cast<int>(std::lround(spec.w * outW)));
  const int bh = std::max(1, static_cast<int>(std::lround(spec.h * outH)));
  if (iw > 2 * bw || ih > 2 * bh) {
    const int tw = std::min(iw, bw);
    const int th = std::min(ih, bh);
    out->rgba.resize(static_cast<size_t>(tw) * th * 4);
    // An exact box (area) filter with rounding: libyuv's loses up to two
    // levels, which would leave an opaque overlay slightly see-through.
    for (int y = 0; y < th; ++y) {
      const int y0 = static_cast<int>(static_cast<int64_t>(y) * ih / th);
      const int y1 = std::max(y0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * ih / th));
      for (int x = 0; x < tw; ++x) {
        const int x0 = static_cast<int>(static_cast<int64_t>(x) * iw / tw);
        const int x1 = std::max(x0 + 1, static_cast<int>(static_cast<int64_t>(x + 1) * iw / tw));
        uint64_t acc[4] = {0, 0, 0, 0};
        for (int sy = y0; sy < y1; ++sy) {
          const uint8_t* row = rgba + (static_cast<size_t>(sy) * iw + x0) * 4;
          for (int sx = x0; sx < x1; ++sx, row += 4) {
            for (int c = 0; c < 4; ++c) acc[c] += row[c];
          }
        }
        const uint64_t n = static_cast<uint64_t>(y1 - y0) * (x1 - x0);
        uint8_t* o = out->rgba.data() + (static_cast<size_t>(y) * tw + x) * 4;
        for (int c = 0; c < 4; ++c) o[c] = static_cast<uint8_t>((acc[c] + n / 2) / n);
      }
    }
    out->width = tw;
    out->height = th;
  } else {
    out->rgba.assign(rgba, rgba + pixels * 4);
    out->width = iw;
    out->height = ih;
  }
  stbi_image_free(rgba);
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
