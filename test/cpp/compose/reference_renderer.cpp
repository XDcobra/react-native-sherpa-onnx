#include "reference_renderer.h"

#include "compose/BlurPlan.h"

#include <algorithm>
#include <cmath>

#include "compose/ColorStage.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace reference {

namespace {

double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

/** Bilinear weights and indices along one axis (clamp to edge). */
void Taps(double u, int n, int* i0, int* i1, double* w1) {
  const double t = u - 0.5;
  const double f = std::floor(t);
  *w1 = t - f;
  *i0 = std::clamp(static_cast<int>(f), 0, n - 1);
  *i1 = std::clamp(static_cast<int>(f) + 1, 0, n - 1);
}

}  // namespace

Vec4 Image::Get(int x, int y) const {
  const size_t i = (static_cast<size_t>(y) * width + x) * 4;
  return {px[i], px[i + 1], px[i + 2], px[i + 3]};
}

void Image::Set(int x, int y, const Vec4& v) {
  const size_t i = (static_cast<size_t>(y) * width + x) * 4;
  px[i] = v[0];
  px[i + 1] = v[1];
  px[i + 2] = v[2];
  px[i + 3] = v[3];
}

Vec4 SampleBilinear(const Image& img, double u, double v) {
  int x0, x1, y0, y1;
  double wx, wy;
  Taps(u, img.width, &x0, &x1, &wx);
  Taps(v, img.height, &y0, &y1, &wy);
  const Vec4 a = img.Get(x0, y0);
  const Vec4 b = img.Get(x1, y0);
  const Vec4 c = img.Get(x0, y1);
  const Vec4 d = img.Get(x1, y1);
  Vec4 o{};
  for (int k = 0; k < 4; ++k) {
    const double top = a[k] + (b[k] - a[k]) * wx;
    const double bot = c[k] + (d[k] - c[k]) * wx;
    o[k] = top + (bot - top) * wy;
  }
  return o;
}

std::array<double, 2> SampleChroma(const Planes& p, int x, int y,
                                   const std::array<double, 2>& offset) {
  const int cw = p.width / 2;
  const int ch = p.height / 2;
  const double u = (x + 0.5) / 2.0 + offset[0];
  const double v = (y + 0.5) / 2.0 + offset[1];
  int x0, x1, y0, y1;
  double wx, wy;
  Taps(u, cw, &x0, &x1, &wx);
  Taps(v, ch, &y0, &y1, &wy);
  std::array<double, 2> o{};
  for (int k = 0; k < 2; ++k) {
    auto at = [&](int cx, int cy) { return p.uv[(static_cast<size_t>(cy) * cw + cx) * 2 + k]; };
    const double top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * wx;
    const double bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * wx;
    o[k] = top + (bot - top) * wy;
  }
  return o;
}

Image YuvToRgb(const Planes& planes, const YuvToRgbParams& params) {
  Image out(planes.width, planes.height);
  for (int y = 0; y < planes.height; ++y) {
    for (int x = 0; x < planes.width; ++x) {
      const auto c = SampleChroma(planes, x, y, params.chromaOffset);
      const Vec3 rgb = EvaluateYuvToRgb(
          params, {planes.y[static_cast<size_t>(y) * planes.width + x], c[0], c[1]});
      out.Set(x, y, {rgb[0], rgb[1], rgb[2], 1.0});
    }
  }
  return out;
}

Planes ToOutput(const Image& canvas, const RgbToYuvParams& params) {
  Planes out(canvas.width, canvas.height);
  for (int y = 0; y < canvas.height; ++y) {
    for (int x = 0; x < canvas.width; ++x) {
      const Vec4 c = canvas.Get(x, y);
      out.y[static_cast<size_t>(y) * canvas.width + x] =
          EvaluateRgbToYuv(params, {c[0], c[1], c[2]})[0];
    }
  }
  const int cw = canvas.width / 2;
  for (int k = 0; k < canvas.height / 2; ++k) {
    for (int j = 0; j < cw; ++j) {
      // The luma position chroma texel (j, k) is sited at.
      const double lx = 2.0 * (j + 0.5 - params.chromaOffset[0]);
      const double ly = 2.0 * (k + 0.5 - params.chromaOffset[1]);
      Vec4 sum{};
      for (double dy : {-0.5, 0.5}) {
        for (double dx : {-0.5, 0.5}) {
          const Vec4 s = SampleBilinear(canvas, lx + dx, ly + dy);
          for (int i = 0; i < 4; ++i) {
            sum[i] += s[i] / 4.0;
          }
        }
      }
      const Vec3 yuv = EvaluateRgbToYuv(params, {sum[0], sum[1], sum[2]});
      out.uv[(static_cast<size_t>(k) * cw + j) * 2] = yuv[1];
      out.uv[(static_cast<size_t>(k) * cw + j) * 2 + 1] = yuv[2];
    }
  }
  return out;
}

std::vector<int> Quantize(const std::vector<double>& samples, double max) {
  std::vector<int> out(samples.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    out[i] = static_cast<int>(std::lround(Clamp01(samples[i]) * max));
  }
  return out;
}

double RoundedBoxDistance(double px, double py, double halfW, double halfH,
                          double radius) {
  const double qx = std::fabs(px) - halfW + radius;
  const double qy = std::fabs(py) - halfH + radius;
  const double outside = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0));
  const double inside = std::min(std::max(qx, qy), 0.0);
  return outside + inside - radius;
}

double MaskCoverage(const Mask& mask, double lx, double ly, double halfW,
                    double halfH) {
  if (mask.shape == MaskShape::None) {
    return (lx >= -halfW && lx < halfW && ly >= -halfH && ly < halfH) ? 1.0 : 0.0;
  }
  const double shortest = std::min(halfW, halfH);
  double r = 0.0;
  if (mask.shape == MaskShape::Rounded) {
    r = std::clamp(mask.cornerRadius, 0.0, shortest);
  } else if (mask.shape == MaskShape::Circle) {
    r = shortest;
  }
  const double d = RoundedBoxDistance(lx, ly, halfW, halfH, r);
  const double feather = mask.feather > 0 ? mask.feather : 1.0;
  return Clamp01(0.5 - d / feather);
}

std::array<double, 2> CanvasToBox(const DestTransform& t, double x, double y) {
  const double a = t.rotationDeg * M_PI / 180.0;
  const double dx = x - t.cx;
  const double dy = y - t.cy;
  // Inverse of the clockwise rotation (y down).
  double lx = dx * std::cos(a) + dy * std::sin(a);
  const double ly = -dx * std::sin(a) + dy * std::cos(a);
  if (t.mirror) {
    lx = -lx;
  }
  return {lx, ly};
}

void Clear(Image* canvas, const Rgba& c) {
  for (int y = 0; y < canvas->height; ++y) {
    for (int x = 0; x < canvas->width; ++x) {
      canvas->Set(x, y, {c.r * c.a, c.g * c.a, c.b * c.a, c.a});
    }
  }
}

void DrawOne(Image* canvas, const Draw& d, const Image& source) {
  const double w = d.dst.width;
  const double h = ResolvedHeight(d.dst, d.srcRect);
  if (w <= 0 || h <= 0 || d.srcRect.w <= 0 || d.srcRect.h <= 0) {
    return;
  }
  const double hw = w / 2.0;
  const double hh = h / 2.0;
  const double feather = d.mask.feather > 0 ? d.mask.feather : 1.0;
  const Rgba& bc = d.border.color;
  for (int y = 0; y < canvas->height; ++y) {
    for (int x = 0; x < canvas->width; ++x) {
      const auto l = CanvasToBox(d.dst, x + 0.5, y + 0.5);
      const double coverage = MaskCoverage(d.mask, l[0], l[1], hw, hh);
      if (coverage <= 0) {
        continue;
      }
      const double u = d.srcRect.x + (l[0] / w + 0.5) * d.srcRect.w;
      const double v = d.srcRect.y + (l[1] / h + 0.5) * d.srcRect.h;
      const Vec4 s = SampleBilinear(source, u, v);
      const double a = d.source.alpha == AlphaMode::Opaque ? 1.0 : s[3];
      const Vec3 straight = a > 0 ? Vec3{s[0] / a, s[1] / a, s[2] / a} : Vec3{0, 0, 0};
      const Vec3 rgb = EvaluateColorStage(d.colour, straight);
      Vec4 layer = {rgb[0] * a, rgb[1] * a, rgb[2] * a, a};
      if (d.border.width > 0) {
        // Distance inside the edge, from the same box as the mask.
        const double r = d.mask.shape == MaskShape::Circle
                             ? std::min(hw, hh)
                             : d.mask.shape == MaskShape::Rounded
                                   ? std::clamp(d.mask.cornerRadius, 0.0, std::min(hw, hh))
                                   : 0.0;
        const double inside = -RoundedBoxDistance(l[0], l[1], hw, hh, r);
        // Border over content (premultiplied), anti-aliased on its inner edge.
        const double ba = Clamp01(0.5 - (inside - d.border.width) / feather) * bc.a;
        layer = {bc.r * ba + layer[0] * (1.0 - ba), bc.g * ba + layer[1] * (1.0 - ba),
                 bc.b * ba + layer[2] * (1.0 - ba), ba + layer[3] * (1.0 - ba)};
      }
      const double m = coverage * std::clamp(d.opacity, 0.0, 1.0);
      const Vec4 dst = canvas->Get(x, y);
      Vec4 o{};
      for (int k = 0; k < 4; ++k) {
        const double src = layer[k] * m;
        o[k] = src + (1.0 - layer[3] * m) * dst[k];
      }
      canvas->Set(x, y, o);
    }
  }
}

namespace {

Image HalveBilinear(const Image& in, int w, int h) {
  Image out(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      out.Set(x, y,
              SampleBilinear(in, (x + 0.5) * in.width / w, (y + 0.5) * in.height / h));
    }
  }
  return out;
}

Image GaussianPass(const Image& in, bool horizontal, double sigma, int taps) {
  Image out(in.width, in.height);
  std::vector<double> weights;
  double total = 0;
  for (int i = -taps; i <= taps; ++i) {
    const double w = std::exp(-0.5 * i * i / (sigma * sigma));
    weights.push_back(w);
    total += w;
  }
  for (int y = 0; y < in.height; ++y) {
    for (int x = 0; x < in.width; ++x) {
      Vec4 sum{0, 0, 0, 0};
      for (int i = -taps; i <= taps; ++i) {
        const int sx = horizontal ? std::clamp(x + i, 0, in.width - 1) : x;
        const int sy = horizontal ? y : std::clamp(y + i, 0, in.height - 1);
        const Vec4 v = in.Get(sx, sy);
        for (int k = 0; k < 4; ++k) {
          sum[k] += v[k] * weights[static_cast<size_t>(i + taps)];
        }
      }
      for (int k = 0; k < 4; ++k) {
        sum[k] /= total;
      }
      out.Set(x, y, sum);
    }
  }
  return out;
}

}  // namespace

void BlurBackgroundInto(Image* canvas, const BlurBackground& blur, const Image& source,
                        const std::function<void(Image*)>& quantize) {
  auto q = [&](Image* img) {
    if (quantize) quantize(img);
  };
  const BlurPlan plan = PlanBlur(canvas->width, canvas->height, blur.radius);
  // 1. The picture covering the canvas, at half size.
  Image level(plan.widths[0], plan.heights[0]);
  Clear(&level, {0, 0, 0, 1});
  Draw d;
  d.source = blur.source;
  d.srcRect = blur.srcRect;
  d.dst = blur.dst;
  d.colour = blur.colour;
  const double sx = static_cast<double>(level.width) / canvas->width;
  const double sy = static_cast<double>(level.height) / canvas->height;
  d.dst.cx *= sx;
  d.dst.cy *= sy;
  d.dst.width *= sx;
  d.dst.height *= sy;
  DrawOne(&level, d, source);
  q(&level);
  // 2. Halvings.
  for (size_t i = 1; i < plan.widths.size(); ++i) {
    level = HalveBilinear(level, plan.widths[i], plan.heights[i]);
    q(&level);
  }
  // 3. Blur.
  level = GaussianPass(level, true, plan.sigmaX, plan.tapsX);
  q(&level);
  level = GaussianPass(level, false, plan.sigmaY, plan.tapsY);
  q(&level);
  // 4. Over the canvas.
  Draw fin;
  fin.source.kind = DrawKind::Image;
  fin.source.alpha = AlphaMode::Opaque;
  fin.source.width = level.width;
  fin.source.height = level.height;
  fin.srcRect = {0, 0, static_cast<double>(level.width), static_cast<double>(level.height)};
  fin.dst.cx = canvas->width / 2.0;
  fin.dst.cy = canvas->height / 2.0;
  fin.dst.width = canvas->width;
  fin.dst.height = canvas->height;
  DrawOne(canvas, fin, level);
}

Image GaussianBlurFull(const Image& img, double sigma) {
  const int taps = std::max(1, static_cast<int>(std::ceil(4.0 * sigma)));
  return GaussianPass(GaussianPass(img, true, sigma, taps), false, sigma, taps);
}

bool Render(const Scene& scene,
            const std::function<const Image*(const Draw&)>& source, Image* canvas) {
  *canvas = Image(scene.canvas.width, scene.canvas.height);
  Clear(canvas, scene.canvas.background.color);
  if (scene.canvas.background.kind == BackgroundKind::Blur) {
    Draw bd;
    bd.source = scene.canvas.background.blur.source;
    const Image* src = source(bd);
    if (src == nullptr) {
      return false;
    }
    BlurBackgroundInto(canvas, scene.canvas.background.blur, *src, nullptr);
  }
  for (const Draw& d : scene.draws) {
    const Image* img = source(d);
    if (img == nullptr) {
      return false;
    }
    DrawOne(canvas, d, *img);
  }
  return true;
}

}  // namespace reference
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
