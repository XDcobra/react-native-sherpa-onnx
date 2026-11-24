// Metal side of the compositor golden tests: the device under test, plus the
// G3 / G4 import hooks through CVMetalTextureCache (IOSurface-backed 420v and
// x420 pixel buffers as plane textures, a BGRA buffer as a render target).

#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include "MetalGpuDevice.h"
#include "golden_common.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::golden;

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace golden {

std::unique_ptr<GpuDevice> CreateGoldenDevice(std::string* error) {
  auto d = CreateMetalGpuDevice();
  if (!d.ok()) {
    *error = d.status.errorCode + ": " + d.status.errorMessage;
    return nullptr;
  }
  std::printf("GPU Metal: %s\n", d.value->caps().renderer.c_str());
  return std::move(d.value);
}

}  // namespace golden
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

namespace {

constexpr int kW = 64;
constexpr int kH = 48;

/** An IOSurface-backed, Metal-compatible pixel buffer. */
CVPixelBufferRef MakePixelBuffer(int w, int h, OSType format) {
  NSDictionary* attrs = @{
    (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
    (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey : @YES,
  };
  CVPixelBufferRef pb = nullptr;
  CVPixelBufferCreate(kCFAllocatorDefault, w, h, format, (__bridge CFDictionaryRef)attrs, &pb);
  return pb;
}

/** Writes the stored samples of `p` (8-bit, or MSB-aligned 16-bit) into a biplanar buffer. */
void FillBiplanar(CVPixelBufferRef pb, const TestPlanes& p) {
  CVPixelBufferLockBaseAddress(pb, 0);
  const int bytes = p.bitDepth > 8 ? 2 : 1;
  for (int plane = 0; plane < 2; ++plane) {
    auto* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, plane));
    const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
    const int w = plane == 0 ? p.width : p.width / 2;
    const int h = plane == 0 ? p.height : p.height / 2;
    const int n = plane == 0 ? 1 : 2;
    const std::vector<uint16_t>& src = plane == 0 ? p.y : p.uv;
    for (int y = 0; y < h; ++y) {
      for (int i = 0; i < w * n; ++i) {
        const uint16_t s = src[static_cast<size_t>(y) * w * n + i];
        if (bytes == 2) {
          std::memcpy(base + y * stride + i * 2, &s, 2);
        } else {
          base[y * stride + i] = static_cast<uint8_t>(s);
        }
      }
    }
  }
  CVPixelBufferUnlockBaseAddress(pb, 0);
}

void RunPixelBuffer(GpuDevice& dev, Renderer& renderer, OSType format, int bits, ColorRange r,
                    ColorMatrix m, const std::string& name) {
  const TestPlanes p = MakePlanes(kW, kH, bits, r);
  CVPixelBufferRef pb = MakePixelBuffer(kW, kH, format);
  ASSERT_NE(pb, nullptr);
  FillBiplanar(pb, p);
  FrameBinding f;
  for (int plane = 0; plane < 2; ++plane) {
    ExternalImageDesc d;
    d.platformImage = pb;
    d.plane = plane;
    d.format = bits > 8 ? (plane ? TextureFormat::Rg16 : TextureFormat::R16)
                        : (plane ? TextureFormat::Rg8 : TextureFormat::R8);
    auto t = dev.ImportExternal(d);
    ASSERT_TRUE(t.ok()) << t.status.errorMessage;
    f.planes[plane] = t.value;
  }
  f.planeCount = 2;
  f.encoding = {m, r};
  f.bitDepth = bits;
  f.layout = bits > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;

  Scene s;
  s.canvas.width = kW;
  s.canvas.height = kH;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.width = kW;
  d.source.height = kH;
  d.source.color.bitDepth = bits;
  d.srcRect = {0, 0, kW, kH};
  d.dst = {kW / 2.0, kH / 2.0, kW, kH, 0, false};
  s.draws.push_back(d);
  const TextureFormat canvas = bits > 8 ? TextureFormat::Rgba16F : TextureFormat::Rgba8;
  auto target = renderer.CreateTarget(kW, kH, canvas);
  ASSERT_TRUE(target.ok());
  ASSERT_TRUE(renderer.Render(s, [&](const Draw&) { return &f; }, target.value).ok);
  // The pixel buffer may go away right after the submission: the device keeps
  // the CVMetalTexture until the command buffer completed.
  dev.ReleaseTexture(f.planes[0]);
  dev.ReleaseTexture(f.planes[1]);
  CVPixelBufferRelease(pb);
  Readout gpu;
  ASSERT_TRUE(ReadTarget(dev, target.value, &gpu).ok);
  renderer.ReleaseTarget(&target.value);

  YuvToRgbParams params;
  ASSERT_TRUE(MakeYuvToRgb(PlaneFormatOf(p, MatrixCode(m)), &params));
  reference::Image inter = reference::YuvToRgb(p.ref, params);
  QuantizeTo(&inter, canvas);
  const reference::Image ref = ReferenceRender(s, {&inter}, canvas);
  if (bits > 8) {
    Expect(name, Compare(gpu, ref.px, 1023, false), kMaxCodes10, kMinPsnr10);
  } else {
    Expect(name, Compare(gpu, ref.px, 255, true), kMaxCodes8, kMinPsnr8);
  }
}

}  // namespace

const char* MatrixName(ColorMatrix m) {
  return m == ColorMatrix::Bt601 ? "bt601" : m == ColorMatrix::Bt709 ? "bt709" : "bt2020";
}

constexpr ColorMatrix kMatrices[] = {ColorMatrix::Bt601, ColorMatrix::Bt709, ColorMatrix::Bt2020};

TEST(ComposeGoldenMetal, Import420vAnd420fPixelBufferPlanes) {
  GOLDEN_DEVICE_OR_SKIP();
  for (ColorMatrix m : kMatrices) {
    RunPixelBuffer(dev, renderer, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 8,
                   ColorRange::Limited, m, std::string("cvpixelbuffer 420v ") + MatrixName(m));
    RunPixelBuffer(dev, renderer, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, 8,
                   ColorRange::Full, m, std::string("cvpixelbuffer 420f ") + MatrixName(m));
  }
}

TEST(ComposeGoldenMetal, ImportX420AndXf20PixelBufferPlanes) {
  GOLDEN_DEVICE_OR_SKIP();
  for (ColorMatrix m : kMatrices) {
    RunPixelBuffer(dev, renderer, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, 10,
                   ColorRange::Limited, m, std::string("cvpixelbuffer x420 ") + MatrixName(m));
    RunPixelBuffer(dev, renderer, kCVPixelFormatType_420YpCbCr10BiPlanarFullRange, 10,
                   ColorRange::Full, m, std::string("cvpixelbuffer xf20 ") + MatrixName(m));
  }
}

TEST(ComposeGoldenMetal, BgraPixelBufferIsARenderTarget) {
  GOLDEN_DEVICE_OR_SKIP();
  CVPixelBufferRef pb = MakePixelBuffer(16, 8, kCVPixelFormatType_32BGRA);
  ASSERT_NE(pb, nullptr);
  ExternalImageDesc d;
  d.platformImage = pb;
  d.format = TextureFormat::Rgba8;
  auto t = dev.ImportExternal(d);
  ASSERT_TRUE(t.ok()) << t.status.errorMessage;
  auto rt = dev.CreateRenderTarget(t.value);
  ASSERT_TRUE(rt.ok()) << rt.status.errorMessage;
  const ClearColor c{0.2f, 0.4f, 0.6f, 1.0f};
  ASSERT_TRUE(dev.BeginPass(rt.value, &c).ok);
  ASSERT_TRUE(dev.EndPass().ok);
  auto f = dev.Submit();
  ASSERT_TRUE(f.ok());
  ASSERT_TRUE(dev.Wait(f.value, 10'000'000).ok);
  dev.ReleaseRenderTarget(rt.value);
  dev.ReleaseTexture(t.value);
  CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
  const auto* px = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pb));
  // BGRA in memory.
  EXPECT_EQ(px[0], 153);
  EXPECT_EQ(px[1], 102);
  EXPECT_EQ(px[2], 51);
  EXPECT_EQ(px[3], 255);
  CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
  CVPixelBufferRelease(pb);
}
