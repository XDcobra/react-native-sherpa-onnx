#pragma once

// CPU reference of the compositor's shaders, in double precision: the input
// stage (`yuv_to_rgb`), the `draw` blend (transform, bilinear sampling,
// premultiplied alpha, mask, border, opacity, colour stage) and `to_output`
// (RGB -> YUV 4:2:0 with chroma siting). The G2 backend golden tests render a
// `Scene` on the GPU and compare the readback against this. Host tests only:
// not part of the SDK sources.

#include <array>
#include <functional>
#include <vector>

#include "compose/ColorMath.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace reference {

using Vec4 = std::array<double, 4>;

/** RGBA, 4 doubles per pixel, row 0 at the top. Premultiplied on the canvas. */
struct Image {
  int width = 0;
  int height = 0;
  std::vector<double> px;

  Image() = default;
  Image(int w, int h) : width(w), height(h), px(static_cast<size_t>(w) * h * 4, 0.0) {}
  Vec4 Get(int x, int y) const;
  void Set(int x, int y, const Vec4& v);
};

/**
 * Bilinear sample with clamp-to-edge, `u` / `v` in texel units: texel i spans
 * [i, i + 1) and its centre is i + 0.5 (GL / Metal convention).
 */
Vec4 SampleBilinear(const Image& img, double u, double v);

/** One 4:2:0 picture as normalised texture samples (Y full size, UV half). */
struct Planes {
  int width = 0;
  int height = 0;
  std::vector<double> y;
  /** Interleaved Cb, Cr; (width / 2) x (height / 2) pairs. */
  std::vector<double> uv;

  Planes() = default;
  Planes(int w, int h)
      : width(w),
        height(h),
        y(static_cast<size_t>(w) * h, 0.0),
        uv(static_cast<size_t>(w / 2) * (h / 2) * 2, 0.0) {}
};

/** Cb / Cr samples at luma pixel (x, y), bilinear, with the siting offset. */
std::array<double, 2> SampleChroma(const Planes& p, int x, int y,
                                   const std::array<double, 2>& offset);

/** `yuv_to_rgb`: opaque RGBA at the planes' size. */
Image YuvToRgb(const Planes& planes, const YuvToRgbParams& params);

/**
 * `to_output`: canvas RGB -> target samples (not rounded). Chroma texel (j, k)
 * is the mean of four bilinear taps around the luma position it is sited at
 * (left siting: [1 2 1] / 4 horizontally around column 2j; rows 2k, 2k + 1).
 */
Planes ToOutput(const Image& canvas, const RgbToYuvParams& params);

/** Rounds samples to `max` codes (255 for 8-bit) and back. */
std::vector<int> Quantize(const std::vector<double>& samples, double max);

/** Signed distance to the edge of a rounded box (negative inside). */
double RoundedBoxDistance(double px, double py, double halfW, double halfH,
                          double radius);

/**
 * Coverage of a draw's mask at box-local (lx, ly) (box centre at 0). `None`
 * is 1 inside the half-open box and 0 outside (no anti-aliasing).
 */
double MaskCoverage(const Mask& mask, double lx, double ly, double halfW,
                    double halfH);

/** Box-local position of canvas point (x, y): undoes translation, rotation, mirror. */
std::array<double, 2> CanvasToBox(const DestTransform& t, double x, double y);

void Clear(Image* canvas, const Rgba& color);

/**
 * Source-over of one draw onto a premultiplied canvas. `source` holds the
 * draw's texture: premultiplied RGBA for `AlphaMode::Premultiplied`, opaque
 * RGBA otherwise. Per fragment: sample, unpremultiply, colour stage,
 * premultiply, border over content, times mask coverage and opacity, then
 * `dst = src + (1 - src.a) * dst`.
 */
void DrawOne(Image* canvas, const Draw& draw, const Image& source);

/**
 * The blur background (E23) as the renderer builds it (`BlurPlan`): the
 * picture drawn at half the canvas size, halved down, blurred horizontally and
 * vertically, then drawn over the canvas bilinearly. `source` is the blur
 * draw's texture; `quantize` (may be null) rounds every pass to its target
 * format, as the GPU path does. The result replaces the clear colour.
 */
void BlurBackgroundInto(Image* canvas, const BlurBackground& blur, const Image& source,
                        const std::function<void(Image*)>& quantize);

/**
 * A true Gaussian blur of `img` at full size (sigma in pixels, clamp-to-edge,
 * taps out to 4 sigma), separable, in double: the yardstick that the
 * downsampled pipeline is measured against.
 */
Image GaussianBlurFull(const Image& img, double sigma);

/** Background, then every draw in list order. `source(draw)` gives its texture. */
bool Render(const Scene& scene,
            const std::function<const Image*(const Draw&)>& source, Image* canvas);

}  // namespace reference
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
