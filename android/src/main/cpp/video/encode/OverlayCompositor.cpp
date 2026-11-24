#include "encode/OverlayCompositor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>

#include "image/decode/vendor/stb_image.h"
#include "libyuv/scale_argb.h"

namespace sherpa_onnx {
namespace video {

namespace {

struct Coeffs {
  double kr;
  double kb;
};

Coeffs CoeffsFor(ColorMatrix m) {
  switch (m) {
    case ColorMatrix::Bt709:
      return {0.2126, 0.0722};
    case ColorMatrix::Bt2020:
      return {0.2627, 0.0593};
    case ColorMatrix::Bt601:
    default:
      return {0.299, 0.114};
  }
}

inline uint8_t ClampU8(int v) {
  return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

int EvenFloor(int v) { return v & ~1; }

bool ValidFraction(double v) { return std::isfinite(v) && v >= 0.0 && v <= 1.0; }

/**
 * Bilinear upscale of 4-channel pixels with exact rounding. libyuv's ARGB
 * upscalers lose up to two levels (a uniform 255 comes out 253), which would
 * leave a fully opaque overlay slightly see-through.
 */
void UpscaleBilinear(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw,
                     int dh) {
  const float fx = static_cast<float>(sw) / static_cast<float>(dw);
  const float fy = static_cast<float>(sh) / static_cast<float>(dh);
  for (int y = 0; y < dh; ++y) {
    const float sy = std::clamp((y + 0.5f) * fy - 0.5f, 0.f, static_cast<float>(sh - 1));
    const int y0 = static_cast<int>(sy);
    const int y1 = std::min(y0 + 1, sh - 1);
    const float wy = sy - static_cast<float>(y0);
    for (int x = 0; x < dw; ++x) {
      const float sx = std::clamp((x + 0.5f) * fx - 0.5f, 0.f, static_cast<float>(sw - 1));
      const int x0 = static_cast<int>(sx);
      const int x1 = std::min(x0 + 1, sw - 1);
      const float wx = sx - static_cast<float>(x0);
      const uint8_t* p00 = src + (static_cast<size_t>(y0) * sw + x0) * 4;
      const uint8_t* p01 = src + (static_cast<size_t>(y0) * sw + x1) * 4;
      const uint8_t* p10 = src + (static_cast<size_t>(y1) * sw + x0) * 4;
      const uint8_t* p11 = src + (static_cast<size_t>(y1) * sw + x1) * 4;
      uint8_t* o = dst + (static_cast<size_t>(y) * dw + x) * 4;
      for (int c = 0; c < 4; ++c) {
        const float top = p00[c] + (p01[c] - p00[c]) * wx;
        const float bot = p10[c] + (p11[c] - p10[c]) * wx;
        o[c] = static_cast<uint8_t>(std::lround(top + (bot - top) * wy));
      }
    }
  }
}

}  // namespace

/**
 * An overlay converted to the frame's colour space, premultiplied by its alpha:
 * `y` = luma excursion over black, `u`/`v` = signed chroma, `a` = alpha. The
 * blend is `out = base + overlay + (255 - a) * (frame - base) / 255`.
 */
struct OverlayCompositor::Prepared {
  size_t specIndex = 0;
  int64_t toUs = 0;
  /** Even-aligned rectangle in output pixels; may extend past the frame. */
  int x0 = 0;
  int y0 = 0;
  int w = 0;
  int h = 0;
  std::vector<uint8_t> y;
  std::vector<uint8_t> a;
  std::vector<int8_t> u;
  std::vector<int8_t> v;
  std::vector<uint8_t> auv;
};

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
    // Byte order does not matter to a box filter: RGBA goes through as "ARGB".
    libyuv::ARGBScale(rgba, iw * 4, iw, ih, out->rgba.data(), tw * 4, tw, th,
                      libyuv::kFilterBox);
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

OverlayCompositor::OverlayCompositor() = default;
OverlayCompositor::~OverlayCompositor() = default;

Status OverlayCompositor::Init(std::vector<ExportOverlaySpec> specs,
                               int frameWidth, int frameHeight,
                               ColorMatrix matrix, ColorRange range) {
  if (frameWidth <= 0 || frameHeight <= 0) {
    return Status::Fail(kErrInvalidArgument, "overlay frame size");
  }
  for (size_t i = 0; i < specs.size(); ++i) {
    const ExportOverlaySpec& s = specs[i];
    const std::string at = "overlay " + std::to_string(i) + ": ";
    if (s.imagePath.empty()) {
      return Status::Fail(kErrInvalidArgument, at + "image is required");
    }
    if (s.toUs <= s.fromUs || s.fromUs < 0) {
      return Status::Fail(kErrInvalidArgument,
                          at + "needs 0 <= fromUs < toUs");
    }
    if (!ValidFraction(s.x) || !ValidFraction(s.y) || !ValidFraction(s.w) ||
        !ValidFraction(s.h) || s.w <= 0.0 || s.h <= 0.0) {
      return Status::Fail(kErrInvalidArgument,
                          at + "x, y, w, h must be fractions of the frame "
                               "(0..1, w and h > 0)");
    }
    if (!ValidFraction(s.opacity)) {
      return Status::Fail(kErrInvalidArgument, at + "opacity must be 0..1");
    }
  }
  specs_ = std::move(specs);
  order_.resize(specs_.size());
  std::iota(order_.begin(), order_.end(), 0);
  std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
    return specs_[a].fromUs < specs_[b].fromUs;
  });
  nextToActivate_ = 0;
  active_.clear();
  frameW_ = frameWidth;
  frameH_ = frameHeight;
  matrix_ = matrix;
  range_ = range;
  decoded_ = 0;
  return Status::Ok();
}

bool OverlayCompositor::empty() const { return specs_.empty(); }

int OverlayCompositor::decodedCount() const { return decoded_; }

Status OverlayCompositor::Prepare(size_t index) {
  const ExportOverlaySpec& s = specs_[index];
  auto p = std::make_unique<Prepared>();
  p->specIndex = index;
  p->toUs = s.toUs;
  p->x0 = EvenFloor(static_cast<int>(std::lround(s.x * frameW_)));
  p->y0 = EvenFloor(static_cast<int>(std::lround(s.y * frameH_)));
  p->w = std::max(2, EvenFloor(static_cast<int>(std::lround(s.w * frameW_)) + 1));
  p->h = std::max(2, EvenFloor(static_cast<int>(std::lround(s.h * frameH_)) + 1));

  int iw = 0;
  int ih = 0;
  int comp = 0;
  unsigned char* rgba = stbi_load(s.imagePath.c_str(), &iw, &ih, &comp, 4);
  if (rgba == nullptr || iw <= 0 || ih <= 0) {
    if (rgba) {
      stbi_image_free(rgba);
    }
    return Status::Fail(kErrInvalidArgument,
                        "overlay " + std::to_string(index) +
                            ": cannot decode image " + s.imagePath);
  }
  ++decoded_;

  // Premultiply before scaling, so transparent pixels do not bleed their colour.
  const double opacity = s.opacity;
  const size_t srcPixels = static_cast<size_t>(iw) * static_cast<size_t>(ih);
  for (size_t i = 0; i < srcPixels; ++i) {
    uint8_t* px = rgba + i * 4;
    const int a = static_cast<int>(std::lround(px[3] * opacity));
    px[0] = static_cast<uint8_t>((px[0] * a + 127) / 255);
    px[1] = static_cast<uint8_t>((px[1] * a + 127) / 255);
    px[2] = static_cast<uint8_t>((px[2] * a + 127) / 255);
    px[3] = static_cast<uint8_t>(a);
  }

  std::vector<uint8_t> scaled;
  const uint8_t* pixels = rgba;
  if (iw != p->w || ih != p->h) {
    scaled.resize(static_cast<size_t>(p->w) * static_cast<size_t>(p->h) * 4);
    if (iw >= p->w && ih >= p->h) {
      const libyuv::FilterMode filter =
          (iw > p->w * 2 || ih > p->h * 2) ? libyuv::kFilterBox
                                            : libyuv::kFilterBilinear;
      libyuv::ARGBScale(rgba, iw * 4, iw, ih, scaled.data(), p->w * 4, p->w,
                        p->h, filter);
    } else {
      UpscaleBilinear(rgba, iw, ih, scaled.data(), p->w, p->h);
    }
    pixels = scaled.data();
  }

  const Coeffs c = CoeffsFor(matrix_);
  const bool full = range_ == ColorRange::Full;
  const double yScale = full ? 255.0 : 219.0;
  const double cScale = full ? 255.0 : 224.0;
  const double kg = 1.0 - c.kr - c.kb;

  const size_t n = static_cast<size_t>(p->w) * static_cast<size_t>(p->h);
  p->y.resize(n);
  p->a.resize(n);
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* px = pixels + i * 4;
    const double yv = (c.kr * px[0] + kg * px[1] + c.kb * px[2]) / 255.0;
    p->y[i] = ClampU8(static_cast<int>(std::lround(yv * yScale)));
    p->a[i] = px[3];
  }
  const int cw = p->w / 2;
  const int ch = p->h / 2;
  const size_t cn = static_cast<size_t>(cw) * static_cast<size_t>(ch);
  p->u.resize(cn);
  p->v.resize(cn);
  p->auv.resize(cn);
  for (int cy = 0; cy < ch; ++cy) {
    for (int cx = 0; cx < cw; ++cx) {
      double r = 0;
      double g = 0;
      double b = 0;
      int a = 0;
      for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          const uint8_t* px =
              pixels + (static_cast<size_t>(cy * 2 + dy) * p->w + cx * 2 + dx) * 4;
          r += px[0];
          g += px[1];
          b += px[2];
          a += px[3];
        }
      }
      r /= 4.0 * 255.0;
      g /= 4.0 * 255.0;
      b /= 4.0 * 255.0;
      const double yv = c.kr * r + kg * g + c.kb * b;
      const double cb = (b - yv) / (2.0 * (1.0 - c.kb));
      const double cr = (r - yv) / (2.0 * (1.0 - c.kr));
      const size_t ci = static_cast<size_t>(cy) * cw + cx;
      p->u[ci] = static_cast<int8_t>(std::clamp<long>(std::lround(cb * cScale), -127, 127));
      p->v[ci] = static_cast<int8_t>(std::clamp<long>(std::lround(cr * cScale), -127, 127));
      p->auv[ci] = static_cast<uint8_t>((a + 2) / 4);
    }
  }
  stbi_image_free(rgba);
  active_.push_back(std::move(p));
  return Status::Ok();
}

Result<bool> OverlayCompositor::Compose(int64_t outPtsUs, const Nv12View& src,
                                        Nv12View* out) {
  Result<bool> r;
  r.value = false;
  if (specs_.empty()) {
    return r;
  }
  // Drop overlays that ended; activate the ones that started.
  active_.erase(std::remove_if(active_.begin(), active_.end(),
                               [&](const std::unique_ptr<Prepared>& p) {
                                 return outPtsUs >= p->toUs;
                               }),
                active_.end());
  while (nextToActivate_ < order_.size() &&
         specs_[order_[nextToActivate_]].fromUs <= outPtsUs) {
    const size_t idx = order_[nextToActivate_++];
    if (outPtsUs >= specs_[idx].toUs) {
      continue;  // Shorter than one frame and already over.
    }
    auto st = Prepare(idx);
    if (!st.ok) {
      r.status = st;
      return r;
    }
  }
  if (active_.empty()) {
    return r;
  }
  if (src.width != frameW_ || src.height != frameH_ || src.y.data == nullptr ||
      src.uv.data == nullptr) {
    r.status = Status::Fail(kErrEncodeFailed, "overlay frame size mismatch");
    return r;
  }
  // Draw in the order the caller listed them (later entries on top).
  std::stable_sort(active_.begin(), active_.end(),
                   [](const std::unique_ptr<Prepared>& a,
                      const std::unique_ptr<Prepared>& b) {
                     return a->specIndex < b->specIndex;
                   });

  const int w = frameW_;
  const int h = frameH_;
  const size_t ySize = static_cast<size_t>(w) * static_cast<size_t>(h);
  const size_t uvSize = static_cast<size_t>(w) * static_cast<size_t>(h / 2);
  scratch_.resize(ySize + uvSize);
  uint8_t* dy = scratch_.data();
  uint8_t* duv = scratch_.data() + ySize;
  for (int row = 0; row < h; ++row) {
    std::memcpy(dy + static_cast<size_t>(row) * w,
                src.y.data + static_cast<size_t>(row) * src.y.stride, w);
  }
  for (int row = 0; row < h / 2; ++row) {
    std::memcpy(duv + static_cast<size_t>(row) * w,
                src.uv.data + static_cast<size_t>(row) * src.uv.stride, w);
  }

  const bool full = range_ == ColorRange::Full;
  const int yBase = full ? 0 : 16;
  for (const auto& p : active_) {
    const int fx0 = std::max(0, p->x0);
    const int fy0 = std::max(0, p->y0);
    const int fx1 = std::min(w, p->x0 + p->w);
    const int fy1 = std::min(h, p->y0 + p->h);
    if (fx1 <= fx0 || fy1 <= fy0) {
      continue;
    }
    for (int fy = fy0; fy < fy1; ++fy) {
      const size_t orow = static_cast<size_t>(fy - p->y0) * p->w;
      uint8_t* drow = dy + static_cast<size_t>(fy) * w;
      for (int fx = fx0; fx < fx1; ++fx) {
        const size_t oi = orow + static_cast<size_t>(fx - p->x0);
        const int a = p->a[oi];
        if (a == 0) {
          continue;
        }
        const int base = drow[fx] - yBase;
        drow[fx] = ClampU8(yBase + p->y[oi] + ((255 - a) * base + 127) / 255);
      }
    }
    const int cw = p->w / 2;
    for (int fy = fy0 / 2; fy < fy1 / 2; ++fy) {
      const size_t orow = static_cast<size_t>(fy - p->y0 / 2) * cw;
      uint8_t* drow = duv + static_cast<size_t>(fy) * w;
      for (int fx = fx0 / 2; fx < fx1 / 2; ++fx) {
        const size_t oi = orow + static_cast<size_t>(fx - p->x0 / 2);
        const int a = p->auv[oi];
        if (a == 0) {
          continue;
        }
        uint8_t* uv = drow + static_cast<size_t>(fx) * 2;
        const int bu = uv[0] - 128;
        const int bv = uv[1] - 128;
        uv[0] = ClampU8(128 + p->u[oi] + ((255 - a) * bu) / 255);
        uv[1] = ClampU8(128 + p->v[oi] + ((255 - a) * bv) / 255);
      }
    }
  }

  out->width = w;
  out->height = h;
  out->y.data = dy;
  out->y.stride = w;
  out->uv.data = duv;
  out->uv.stride = w;
  r.value = true;
  return r;
}

}  // namespace video
}  // namespace sherpa_onnx
