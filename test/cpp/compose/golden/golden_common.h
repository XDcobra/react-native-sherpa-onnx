#pragma once

// Shared pieces of the compositor golden tests: the device under test (made by
// the backend's main file), plane fixtures, readback, the CPU reference of the
// GPU pipeline as built (intermediates and the canvas rounded to their texture
// formats after every pass), and the comparison with its tolerances.
//
// The suite runs on Metal (macOS host in ctest, iOS simulator) and on GLES
// (an Android binary, scripts/compose/run_gles_goldens.sh).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "compose/CanvasFormat.h"
#include "compose/ColorMath.h"
#include "compose/GpuDevice.h"
#include "compose/Renderer.h"
#include "compose/Scene.h"
#include "reference_renderer.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace golden {

/** Made by the backend's main file. Null with `error` set when unavailable. */
std::unique_ptr<GpuDevice> CreateGoldenDevice(std::string* error);

/** The device and renderer shared by every test of the binary. */
struct Env {
  std::unique_ptr<GpuDevice> device;
  std::unique_ptr<Renderer> renderer;
  std::string error;

  static Env& Get() {
    static Env env = [] {
      Env e;
      e.device = CreateGoldenDevice(&e.error);
      if (e.device) {
        e.renderer = std::make_unique<Renderer>(e.device.get());
      }
      return e;
    }();
    return env;
  }
};

#define GOLDEN_DEVICE_OR_SKIP()                                     \
  auto& env = ::sherpa_onnx::video::compose::golden::Env::Get();    \
  if (!env.device) {                                                \
    GTEST_SKIP() << "no GPU device: " << env.error;                 \
  }                                                                 \
  GpuDevice& dev = *env.device;                                     \
  Renderer& renderer = *env.renderer;                               \
  (void)dev;                                                        \
  (void)renderer

// --- Tolerances ----------------------------------------------------------------
// The shaders compute in float, the reference in double. Every pass rounds to
// its target format on both sides, so what is left is float rounding and the
// hardware's filter weight precision: at most one code of the target.

/** 8-bit targets (RGBA8 / R8 / RG8), in 8-bit codes. */
inline constexpr double kMaxCodes8 = 1.0;
inline constexpr double kMinPsnr8 = 48.0;
/** 10-bit content on RGBA16F / RGB10_A2 / R16 targets, in 10-bit codes. */
inline constexpr double kMaxCodes10 = 1.0;
inline constexpr double kMinPsnr10 = 58.0;
/**
 * Draws that resample a texture (scaled or rotated) onto a 10-bit target. The
 * hardware resolves bilinear filtering in fixed point; at 10-bit resolution
 * that shows as up to 2 codes on high-contrast texels (Apple M4: 31 of 22 000
 * samples). No rounding of the reference weights to 1/2^n reproduces it, so it
 * is a bound, not a model. Pixel-aligned 10-bit draws stay within 0.5 codes.
 */
inline constexpr double kMaxCodes10Resampled = 2.0;

// --- Half floats -----------------------------------------------------------------

inline float HalfToFloat(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1;
  const int exp = (h >> 10) & 0x1f;
  const uint32_t mant = h & 0x3ff;
  float v;
  if (exp == 0) {
    v = std::ldexp(static_cast<float>(mant), -24);
  } else if (exp == 31) {
    v = mant ? NAN : INFINITY;
  } else {
    v = std::ldexp(static_cast<float>(mant | 0x400), exp - 25);
  }
  return sign ? -v : v;
}

/** Round to nearest even, as a GPU writes a half-float target. */
inline uint16_t FloatToHalf(float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000;
  const int exp = static_cast<int>((x >> 23) & 0xff) - 127 + 15;
  uint32_t mant = x & 0x7fffff;
  if (((x >> 23) & 0xff) == 0xff) {
    return static_cast<uint16_t>(sign | 0x7c00 | (mant ? 0x200 : 0));
  }
  if (exp >= 31) {
    return static_cast<uint16_t>(sign | 0x7c00);
  }
  if (exp <= 0) {
    if (exp < -10) {
      return static_cast<uint16_t>(sign);
    }
    mant |= 0x800000;
    const int shift = 14 - exp;
    uint32_t h = mant >> shift;
    const uint32_t rem = mant & ((1u << shift) - 1);
    const uint32_t half = 1u << (shift - 1);
    if (rem > half || (rem == half && (h & 1))) {
      ++h;
    }
    return static_cast<uint16_t>(sign | h);
  }
  uint32_t h = (static_cast<uint32_t>(exp) << 10) | (mant >> 13);
  const uint32_t rem = mant & 0x1fff;
  if (rem > 0x1000 || (rem == 0x1000 && (h & 1))) {
    ++h;
  }
  return static_cast<uint16_t>(sign | h);
}

inline double RoundHalf(double v) { return HalfToFloat(FloatToHalf(static_cast<float>(v))); }

// --- Reference of the pipeline as built -----------------------------------------

/** Rounds every channel to what a target of `f` stores. */
inline void QuantizeTo(reference::Image* img, TextureFormat f) {
  for (size_t i = 0; i < img->px.size(); ++i) {
    double& v = img->px[i];
    const bool alpha = i % 4 == 3;
    switch (f) {
      case TextureFormat::Rgba16F:
        v = RoundHalf(v);
        break;
      case TextureFormat::Rgb10A2:
        v = alpha ? std::lround(std::clamp(v, 0.0, 1.0) * 3.0) / 3.0
                  : std::lround(std::clamp(v, 0.0, 1.0) * 1023.0) / 1023.0;
        break;
      default:
        v = std::lround(std::clamp(v, 0.0, 1.0) * 255.0) / 255.0;
        break;
    }
  }
}

/**
 * The scene on the CPU as the GPU path computes it: background, then each draw
 * from its source image, the canvas rounded to `canvas` after the clear and
 * after every draw (each draw is one blend into the stored canvas).
 */
inline reference::Image ReferenceRender(const Scene& scene,
                                        const std::vector<const reference::Image*>& sources,
                                        TextureFormat canvas) {
  reference::Image img(scene.canvas.width, scene.canvas.height);
  reference::Clear(&img, scene.canvas.background.color);
  QuantizeTo(&img, canvas);
  for (size_t i = 0; i < scene.draws.size(); ++i) {
    reference::DrawOne(&img, scene.draws[i], *sources[i]);
    QuantizeTo(&img, canvas);
  }
  return img;
}

// --- Plane fixtures ----------------------------------------------------------------

/**
 * One 4:2:0 picture with known codes. The pattern is asymmetric in x and y (a
 * flip or a transposition changes it), has smooth ramps, single-pixel detail,
 * a saturated block and chroma that moves both ways.
 */
struct TestPlanes {
  int width = 0;
  int height = 0;
  int bitDepth = 8;
  ColorRange range = ColorRange::Limited;
  /** Stored samples: 8-bit codes, or 10-bit codes << 6 (MSB-aligned, P010 / x420). */
  std::vector<uint16_t> y;
  std::vector<uint16_t> uv;
  /** The same as normalised texture samples. */
  reference::Planes ref;
};

inline TestPlanes MakePlanes(int w, int h, int bitDepth, ColorRange range) {
  TestPlanes p;
  p.width = w;
  p.height = h;
  p.bitDepth = bitDepth;
  p.range = range;
  p.ref = reference::Planes(w, h);
  const CodeLevels lv = LevelsFor(range, bitDepth);
  const double maxCode = (1 << bitDepth) - 1;
  const int shift = bitDepth > 8 ? 16 - bitDepth : 0;
  const double sampleMax = bitDepth > 8 ? 65535.0 : 255.0;
  auto store = [&](double code) {
    const int c = static_cast<int>(std::lround(std::clamp(code, 0.0, maxCode)));
    return static_cast<uint16_t>(c << shift);
  };
  p.y.resize(static_cast<size_t>(w) * h);
  for (int yy = 0; yy < h; ++yy) {
    for (int xx = 0; xx < w; ++xx) {
      double f = (xx * 5.0 + yy * 2.0) / (w * 5.0 + h * 2.0);
      f += ((xx * 13 + yy * 29) % 17) / 170.0 - 0.05;
      if (xx >= w / 4 && xx < w / 2 && yy >= h / 5 && yy < h / 2) {
        f = 0.95;
      }
      if (xx > w - w / 6 && yy > h - h / 4) {
        f = 0.02;
      }
      const uint16_t s = store(lv.black + lv.yRange * std::clamp(f, 0.0, 1.0));
      p.y[static_cast<size_t>(yy) * w + xx] = s;
      p.ref.y[static_cast<size_t>(yy) * w + xx] = s / sampleMax;
    }
  }
  const int cw = w / 2;
  const int ch = h / 2;
  p.uv.resize(static_cast<size_t>(cw) * ch * 2);
  for (int yy = 0; yy < ch; ++yy) {
    for (int xx = 0; xx < cw; ++xx) {
      double cb = 0.45 * (2.0 * xx / std::max(cw - 1, 1) - 1.0);
      double cr = 0.4 * (1.0 - 2.0 * yy / std::max(ch - 1, 1)) + ((xx + 2 * yy) % 5) * 0.02;
      if (xx >= cw / 2 && xx < cw / 2 + cw / 4 && yy < ch / 3) {
        cb = -0.45;  // a saturated patch: clips in RGB on purpose
        cr = 0.48;
      }
      const uint16_t sb = store(lv.mid + lv.cRange * std::clamp(cb, -0.5, 0.5));
      const uint16_t sr = store(lv.mid + lv.cRange * std::clamp(cr, -0.5, 0.5));
      const size_t i = (static_cast<size_t>(yy) * cw + xx) * 2;
      p.uv[i] = sb;
      p.uv[i + 1] = sr;
      p.ref.uv[i] = sb / sampleMax;
      p.ref.uv[i + 1] = sr / sampleMax;
    }
  }
  return p;
}

inline YuvPlaneFormat PlaneFormatOf(const TestPlanes& p, int matrix) {
  YuvPlaneFormat f;
  f.matrix = matrix;
  f.range = p.range;
  f.bitDepth = p.bitDepth;
  f.layout = p.bitDepth > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  f.siting = ChromaSiting::Left;
  return f;
}

/** Plane textures on the device, released with the object. */
struct UploadedPlanes {
  GpuDevice* dev = nullptr;
  FrameBinding binding;
  ~UploadedPlanes() {
    if (dev) {
      for (int i = 0; i < binding.planeCount; ++i) {
        dev->ReleaseTexture(binding.planes[i]);
      }
    }
  }
};

/**
 * Uploads `p` as R8 / RG8, R16 / RG16, or (`integer`) R16Uint / Rg16Uint and
 * fills the binding with the frame's matrix and range.
 */
inline std::unique_ptr<UploadedPlanes> UploadPlanes(GpuDevice& dev, const TestPlanes& p,
                                                    ColorMatrix matrix, bool integer,
                                                    std::string* error) {
  auto up = std::make_unique<UploadedPlanes>();
  const bool deep = p.bitDepth > 8;
  const TextureFormat yf = deep ? (integer ? TextureFormat::R16Uint : TextureFormat::R16)
                                : TextureFormat::R8;
  const TextureFormat cf = deep ? (integer ? TextureFormat::Rg16Uint : TextureFormat::Rg16)
                                : TextureFormat::Rg8;
  std::vector<uint8_t> y8;
  std::vector<uint8_t> uv8;
  if (!deep) {
    y8.assign(p.y.begin(), p.y.end());
    uv8.assign(p.uv.begin(), p.uv.end());
  }
  const int cw = p.width / 2;
  const int ch = p.height / 2;
  struct Plane {
    TextureFormat f;
    int w, h;
    const void* data;
  } planes[2] = {{yf, p.width, p.height, deep ? static_cast<const void*>(p.y.data()) : y8.data()},
                 {cf, cw, ch, deep ? static_cast<const void*>(p.uv.data()) : uv8.data()}};
  for (int i = 0; i < 2; ++i) {
    TextureDesc d;
    d.format = planes[i].f;
    d.width = planes[i].w;
    d.height = planes[i].h;
    auto t = dev.CreateTexture(d);
    if (!t.ok()) {
      *error = t.status.errorMessage;
      return nullptr;
    }
    up->dev = &dev;
    up->binding.planes[i] = t.value;
    up->binding.planeCount = i + 1;
    TextureUpload u;
    u.data = planes[i].data;
    u.stride = static_cast<size_t>(planes[i].w) * BytesPerPixel(planes[i].f);
    u.width = planes[i].w;
    u.height = planes[i].h;
    const Status st = dev.UploadTexture(t.value, u);
    if (!st.ok) {
      *error = st.errorMessage;
      return nullptr;
    }
  }
  up->binding.integerPlanes = integer && deep;
  up->binding.encoding.matrix = matrix;
  up->binding.encoding.range = p.range;
  up->binding.bitDepth = p.bitDepth;
  up->binding.layout = deep ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  return up;
}

/** A premultiplied RGBA8 test image (alpha ramp, colour that differs per corner). */
struct TestImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  reference::Image ref;
};

inline TestImage MakeImage(int w, int h) {
  TestImage im;
  im.width = w;
  im.height = h;
  im.rgba.resize(static_cast<size_t>(w) * h * 4);
  im.ref = reference::Image(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double a = std::clamp(0.25 + 0.75 * x / std::max(w - 1, 1) - 0.2 * (y % 3), 0.0, 1.0);
      const double r = static_cast<double>(x) / std::max(w - 1, 1);
      const double g = static_cast<double>(y) / std::max(h - 1, 1);
      const double b = ((x / 3 + y / 2) % 2) ? 0.9 : 0.1;
      const uint8_t c[4] = {static_cast<uint8_t>(std::lround(r * a * 255)),
                            static_cast<uint8_t>(std::lround(g * a * 255)),
                            static_cast<uint8_t>(std::lround(b * a * 255)),
                            static_cast<uint8_t>(std::lround(a * 255))};
      std::memcpy(&im.rgba[(static_cast<size_t>(y) * w + x) * 4], c, 4);
      im.ref.Set(x, y, {c[0] / 255.0, c[1] / 255.0, c[2] / 255.0, c[3] / 255.0});
    }
  }
  return im;
}

inline uint32_t UploadImage(GpuDevice& dev, const TestImage& im) {
  TextureDesc d;
  d.format = TextureFormat::Rgba8;
  d.width = im.width;
  d.height = im.height;
  auto t = dev.CreateTexture(d);
  if (!t.ok()) {
    return 0;
  }
  TextureUpload u;
  u.data = im.rgba.data();
  u.stride = static_cast<size_t>(im.width) * 4;
  u.width = im.width;
  u.height = im.height;
  return dev.UploadTexture(t.value, u).ok ? t.value : 0;
}

// --- Readback ------------------------------------------------------------------------

/** A readback as doubles 0..1, `channels` per pixel, row 0 at the top. */
struct Readout {
  int width = 0;
  int height = 0;
  int channels = 0;
  std::vector<double> v;
  double At(int x, int y, int c) const {
    return v[(static_cast<size_t>(y) * width + x) * channels + c];
  }
};

inline int ChannelsOf(TextureFormat f) {
  switch (f) {
    case TextureFormat::R8:
    case TextureFormat::R16:
    case TextureFormat::R16Uint:
      return 1;
    case TextureFormat::Rg8:
    case TextureFormat::Rg16:
    case TextureFormat::Rg16Uint:
      return 2;
    default:
      return 4;
  }
}

inline Status ReadTarget(GpuDevice& dev, const TargetTexture& t, Readout* out) {
  auto rb = dev.RequestReadback(t.target, {0, 0, t.width, t.height});
  if (!rb.ok()) {
    return rb.status;
  }
  auto fence = dev.Submit();
  if (!fence.ok()) {
    return fence.status;
  }
  Status st = dev.Wait(fence.value, 10'000'000);
  if (!st.ok) {
    return st;
  }
  const int bpp = BytesPerPixel(t.format);
  std::vector<uint8_t> raw(static_cast<size_t>(t.width) * t.height * bpp);
  st = dev.ReadPixels(rb.value, raw.data(), static_cast<size_t>(t.width) * bpp);
  if (!st.ok) {
    return st;
  }
  out->width = t.width;
  out->height = t.height;
  out->channels = ChannelsOf(t.format);
  out->v.resize(static_cast<size_t>(t.width) * t.height * out->channels);
  const size_t n = static_cast<size_t>(t.width) * t.height;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* px = &raw[i * bpp];
    double* o = &out->v[i * out->channels];
    switch (t.format) {
      case TextureFormat::Rgba16F:
        for (int c = 0; c < 4; ++c) {
          uint16_t h;
          std::memcpy(&h, px + 2 * c, 2);
          o[c] = HalfToFloat(h);
        }
        break;
      case TextureFormat::Rgb10A2: {
        uint32_t w;
        std::memcpy(&w, px, 4);
        o[0] = (w & 1023) / 1023.0;
        o[1] = ((w >> 10) & 1023) / 1023.0;
        o[2] = ((w >> 20) & 1023) / 1023.0;
        o[3] = ((w >> 30) & 3) / 3.0;
        break;
      }
      case TextureFormat::R16:
      case TextureFormat::Rg16:
      case TextureFormat::R16Uint:
      case TextureFormat::Rg16Uint:
        for (int c = 0; c < out->channels; ++c) {
          uint16_t s;
          std::memcpy(&s, px + 2 * c, 2);
          o[c] = s / 65535.0;
        }
        break;
      default:
        for (int c = 0; c < out->channels; ++c) {
          o[c] = px[c] / 255.0;
        }
        break;
    }
  }
  return Status::Ok();
}

// --- Comparison ----------------------------------------------------------------------

struct Diff {
  double maxCodes = 0;
  double psnr = 0;
  int worstX = -1;
  int worstY = -1;
  int worstC = -1;
  double worstGpu = 0;
  double worstRef = 0;
  /** Samples more than one code off. */
  int overOne = 0;
};

/**
 * GPU against reference in codes of `codeMax` (255 or 1023). 8-bit targets
 * store codes, so the reference is rounded first; float targets are compared
 * as they are. PSNR over all channels, peak 1.
 */
inline Diff Compare(const Readout& gpu, const std::vector<double>& ref, double codeMax,
                    bool roundReference) {
  Diff d;
  double se = 0;
  const size_t n = gpu.v.size();
  for (size_t i = 0; i < n; ++i) {
    const double r = roundReference ? std::lround(std::clamp(ref[i], 0.0, 1.0) * codeMax) / codeMax
                                    : ref[i];
    const double e = std::fabs(gpu.v[i] - r) * codeMax;
    se += (gpu.v[i] - r) * (gpu.v[i] - r);
    if (e > 1.0 + 1e-9) {
      ++d.overOne;
      if (std::getenv("GOLDEN_VERBOSE") && d.overOne <= 40) {
        const size_t px = i / gpu.channels;
        std::printf("  over 1: (%zu, %zu) c%zu gpu %.3f ref %.3f\n", px % gpu.width,
                    px / gpu.width, i % gpu.channels, gpu.v[i] * codeMax, r * codeMax);
      }
    }
    if (e > d.maxCodes) {
      d.maxCodes = e;
      const size_t px = i / gpu.channels;
      d.worstX = static_cast<int>(px % gpu.width);
      d.worstY = static_cast<int>(px / gpu.width);
      d.worstC = static_cast<int>(i % gpu.channels);
      d.worstGpu = gpu.v[i] * codeMax;
      d.worstRef = r * codeMax;
    }
  }
  const double mse = n ? se / n : 0;
  d.psnr = mse > 0 ? 10.0 * std::log10(1.0 / mse) : 200.0;
  return d;
}

inline std::vector<double> Flatten(const reference::Image& img) { return img.px; }

/** Prints one result line (collected by the run scripts) and checks the bounds. */
inline void Expect(const std::string& name, const Diff& d, double maxCodes, double minPsnr) {
  std::printf("GOLDEN %-44s max %.3f codes  psnr %6.2f dB  >1 code: %d  (bounds %.2f / %.1f)\n",
              name.c_str(), d.maxCodes, d.psnr, d.overOne, maxCodes, minPsnr);
  std::fflush(stdout);
  // Codes are compared as doubles: allow the last bits of float noise.
  EXPECT_LE(d.maxCodes, maxCodes + 1e-6) << name << ": worst at (" << d.worstX << ", " << d.worstY
                                  << ") channel " << d.worstC << ": gpu " << d.worstGpu
                                  << " reference " << d.worstRef;
  EXPECT_GE(d.psnr, minPsnr) << name;
}

}  // namespace golden
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
