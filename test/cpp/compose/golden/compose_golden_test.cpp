// Compositor golden tests: known planes and images -> Scene -> GPU -> readback,
// compared with the CPU reference (reference_renderer) within one code of the
// target format. Backend-independent; the device comes from the backend's main
// file (Metal: golden_metal_main.mm, GLES: golden_gles_main.cpp).
//
// Covered: NV12 / P010 in BT.601 / 709 / 2020, limited and full range (norm16
// and integer planes); the draw blend (premultiplied, rect / rounded / circle
// masks with anti-aliasing, border, opacity, rotation); rotation 90 / 180 / 270
// with mirror, maxSide scaling, an E3 overlay and a blank through the real
// SceneBuilder; to_output Y / CbCr planes (8- and 10-bit) and RGBA; the RGBA16F
// and RGB10_A2 canvases; a non-identity colour stage (SDR on PQ); E23 framing
// and blur; E24 layers of several sources (z-order, masks, border, opacity,
// rotation, a seamless grid) and E16 still segments.

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

#include "compose/ColorStage.h"
#include "compose/CubeLut.h"
#include "compose/LutTextures.h"
#include "compose/SceneBuilder.h"
#include "core/Timeline.h"
#include "encode/ExportPlan.h"
#include "golden_common.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::golden;

namespace {

/**
 * Releases the shared device before static destruction: at process exit the
 * GL / Metal driver may already be torn down (GLES crashed in eglMakeCurrent).
 */
class ReleaseDeviceAtEnd : public ::testing::Environment {
 public:
  void TearDown() override {
    Env& env = Env::Get();
    env.renderer.reset();
    env.device.reset();
  }
};
::testing::Environment* const kReleaseDevice =
    ::testing::AddGlobalTestEnvironment(new ReleaseDeviceAtEnd);

constexpr int kW = 64;
constexpr int kH = 48;
constexpr int64_t kF = 33333;

int MatrixCodeOf(ColorMatrix m) { return MatrixCode(m); }

const char* MatrixName(ColorMatrix m) {
  return m == ColorMatrix::Bt601 ? "601" : m == ColorMatrix::Bt709 ? "709" : "2020";
}

/** A video draw that fills a canvas of the source's size. */
Scene VideoScene(int w, int h, const TestPlanes& p, ColorMatrix m) {
  Scene s;
  s.canvas.width = w;
  s.canvas.height = h;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = 0;
  d.source.width = p.width;
  d.source.height = p.height;
  d.source.color.matrix = MatrixCodeOf(m);
  d.source.color.range = p.range;
  d.source.color.bitDepth = p.bitDepth;
  d.source.color.layout = p.bitDepth > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  d.srcRect = {0, 0, static_cast<double>(p.width), static_cast<double>(p.height)};
  d.dst = {w / 2.0, h / 2.0, static_cast<double>(w), static_cast<double>(h), 0, false};
  s.draws.push_back(d);
  return s;
}

/** The reference intermediate of a video source: yuv_to_rgb rounded to its format. */
reference::Image ReferenceIntermediate(const TestPlanes& p, ColorMatrix m, TextureFormat f) {
  YuvToRgbParams params;
  EXPECT_TRUE(MakeYuvToRgb(PlaneFormatOf(p, MatrixCodeOf(m)), &params));
  reference::Image img = reference::YuvToRgb(p.ref, params);
  QuantizeTo(&img, f);
  return img;
}

/** Renders `scene` into a fresh canvas of `format` and reads it back. */
Status RenderAndRead(GpuDevice& dev, Renderer& renderer, const Scene& scene,
                     const FrameBinding* frame, TextureFormat format, Readout* out,
                     TargetTexture* keepCanvas = nullptr) {
  auto canvas = renderer.CreateTarget(scene.canvas.width, scene.canvas.height, format);
  if (!canvas.ok()) {
    return canvas.status;
  }
  Status st = renderer.Render(scene, [&](const Draw&) { return frame; }, canvas.value);
  if (st.ok) {
    st = ReadTarget(dev, canvas.value, out);
  }
  if (keepCanvas != nullptr && st.ok) {
    *keepCanvas = canvas.value;
  } else {
    renderer.ReleaseTarget(&canvas.value);
  }
  return st;
}

bool Renderable(GpuDevice& dev, TextureFormat f) {
  if (f == TextureFormat::Rgba16F) {
    return HalfFloatRenderable(dev.caps());
  }
  return true;
}

}  // namespace

// --- Input stage ---------------------------------------------------------------------

TEST(ComposeGolden, Nv12EveryMatrixAndRange) {
  GOLDEN_DEVICE_OR_SKIP();
  for (ColorMatrix m : {ColorMatrix::Bt601, ColorMatrix::Bt709, ColorMatrix::Bt2020}) {
    for (ColorRange r : {ColorRange::Limited, ColorRange::Full}) {
      const TestPlanes p = MakePlanes(kW, kH, 8, r);
      std::string err;
      auto up = UploadPlanes(dev, p, m, false, &err);
      ASSERT_NE(up, nullptr) << err;
      const Scene s = VideoScene(kW, kH, p, m);
      Readout gpu;
      const Status st = RenderAndRead(dev, renderer, s, &up->binding, TextureFormat::Rgba8, &gpu);
      ASSERT_TRUE(st.ok) << st.errorMessage;
      const reference::Image inter = ReferenceIntermediate(p, m, TextureFormat::Rgba8);
      const reference::Image ref = ReferenceRender(s, {&inter}, TextureFormat::Rgba8);
      Expect(std::string("nv12 bt") + MatrixName(m) + (r == ColorRange::Full ? " full" : " limited"),
             Compare(gpu, ref.px, 255, true), kMaxCodes8, kMinPsnr8);
    }
  }
}

namespace {

void RunTenBit(GpuDevice& dev, Renderer& renderer, bool integer) {
  const TextureFormat canvas =
      HalfFloatRenderable(dev.caps()) ? TextureFormat::Rgba16F : TextureFormat::Rgb10A2;
  for (ColorMatrix m : {ColorMatrix::Bt601, ColorMatrix::Bt709, ColorMatrix::Bt2020}) {
    for (ColorRange r : {ColorRange::Limited, ColorRange::Full}) {
      const TestPlanes p = MakePlanes(kW, kH, 10, r);
      std::string err;
      auto up = UploadPlanes(dev, p, m, integer, &err);
      ASSERT_NE(up, nullptr) << err;
      const Scene s = VideoScene(kW, kH, p, m);
      Readout gpu;
      const Status st = RenderAndRead(dev, renderer, s, &up->binding, canvas, &gpu);
      ASSERT_TRUE(st.ok) << st.errorMessage;
      const TextureFormat inter = Renderer::IntermediateFormat(dev.caps(), canvas, 10);
      const reference::Image img = ReferenceIntermediate(p, m, inter);
      const reference::Image ref = ReferenceRender(s, {&img}, canvas);
      Expect(std::string("p010 ") + (integer ? "uint " : "norm16 ") + "bt" + MatrixName(m) +
                 (r == ColorRange::Full ? " full" : " limited"),
             Compare(gpu, ref.px, 1023, canvas == TextureFormat::Rgb10A2), kMaxCodes10,
             kMinPsnr10);
    }
  }
}

}  // namespace

TEST(ComposeGolden, P010Norm16Planes) {
  GOLDEN_DEVICE_OR_SKIP();
  if (dev.caps().backend == Backend::Gles3 && !dev.caps().textureNorm16) {
    GTEST_SKIP() << "no GL_EXT_texture_norm16 (the integer planes cover 10-bit here)";
  }
  RunTenBit(dev, renderer, false);
}

TEST(ComposeGolden, P010IntegerPlanes) {
  GOLDEN_DEVICE_OR_SKIP();
  RunTenBit(dev, renderer, true);
}

TEST(ComposeGolden, PlaneFormatsFromCapsRenderTenBit) {
  GOLDEN_DEVICE_OR_SKIP();
  // What the renderer gets in production: the formats SelectPlaneFormats picks.
  TextureFormat yf, cf;
  ASSERT_TRUE(SelectPlaneFormats(dev.caps(), 10, &yf, &cf).ok);
  RunTenBit(dev, renderer, yf == TextureFormat::R16Uint);
}

// --- The draw blend --------------------------------------------------------------------

namespace {

/**
 * A video background stretched over the canvas and three premultiplied image
 * draws: an anti-aliased rect, a rotated rounded rect with a border and
 * opacity, and a mirrored, rotated circle with a border.
 */
Scene BlendScene(const TestPlanes& p, ColorMatrix m, const TestImage& im, uint32_t imageTex) {
  Scene s = VideoScene(96, 64, p, m);
  s.canvas.background.color = {0.1, 0.2, 0.3, 1.0};
  // The video does not cover the whole canvas, so the background shows.
  s.draws[0].dst = {46.0, 33.0, 88.0, 58.0, 0, false};
  Draw img;
  img.source.kind = DrawKind::Image;
  img.source.width = im.width;
  img.source.height = im.height;
  img.source.alpha = AlphaMode::Premultiplied;
  img.source.color = ImageSourceColor();
  img.source.texture = imageTex;
  img.srcRect = {0, 0, static_cast<double>(im.width), static_cast<double>(im.height)};
  img.layer = 0;

  Draw a = img;
  a.dst = {20.25, 19.5, 27.0, 0, 0, false};
  a.mask.shape = MaskShape::Rect;
  a.mask.feather = 1.0;
  s.draws.push_back(a);

  Draw b = img;
  b.srcRect = {2, 1, im.width - 4.0, im.height - 3.0};
  b.dst = {60.0, 24.0, 34.0, 22.0, 30.0, false};
  b.mask.shape = MaskShape::Rounded;
  b.mask.cornerRadius = 6.0;
  b.mask.feather = 1.5;
  b.border.width = 2.0;
  b.border.color = {1.0, 0.9, 0.2, 0.8};
  b.opacity = 0.8;
  s.draws.push_back(b);

  Draw c = img;
  c.dst = {50.0, 45.0, 28.0, 28.0, 200.0, true};
  c.mask.shape = MaskShape::Circle;
  c.mask.feather = 1.0;
  c.border.width = 3.0;
  c.border.color = {0.0, 1.0, 0.5, 1.0};
  c.opacity = 0.6;
  s.draws.push_back(c);
  return s;
}

}  // namespace

TEST(ComposeGolden, DrawBlendMasksBorderOpacityRgba8) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  const TestImage im = MakeImage(24, 18);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  const Scene s = BlendScene(p, ColorMatrix::Bt709, im, tex);
  Readout gpu;
  const Status st = RenderAndRead(dev, renderer, s, &up->binding, TextureFormat::Rgba8, &gpu);
  dev.ReleaseTexture(tex);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  const reference::Image inter = ReferenceIntermediate(p, ColorMatrix::Bt709, TextureFormat::Rgba8);
  const reference::Image ref = ReferenceRender(s, {&inter, &im.ref, &im.ref, &im.ref},
                                               TextureFormat::Rgba8);
  Expect("blend masks border opacity rgba8", Compare(gpu, ref.px, 255, true), kMaxCodes8,
         kMinPsnr8);
}

TEST(ComposeGolden, TenBitCanvasesRgba16FAndRgb10A2) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 10, ColorRange::Limited);
  TextureFormat yf, cf;
  ASSERT_TRUE(SelectPlaneFormats(dev.caps(), 10, &yf, &cf).ok);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt2020, yf == TextureFormat::R16Uint, &err);
  ASSERT_NE(up, nullptr) << err;
  const TestImage im = MakeImage(24, 18);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  const Scene s = BlendScene(p, ColorMatrix::Bt2020, im, tex);
  for (TextureFormat canvas : {TextureFormat::Rgba16F, TextureFormat::Rgb10A2}) {
    if (!Renderable(dev, canvas)) {
      std::printf("GOLDEN %-44s skipped: not renderable here\n", "blend 10-bit rgba16f");
      continue;
    }
    Readout gpu;
    const Status st = RenderAndRead(dev, renderer, s, &up->binding, canvas, &gpu);
    ASSERT_TRUE(st.ok) << st.errorMessage;
    const reference::Image inter = ReferenceIntermediate(
        p, ColorMatrix::Bt2020, Renderer::IntermediateFormat(dev.caps(), canvas, 10));
    const reference::Image ref = ReferenceRender(s, {&inter, &im.ref, &im.ref, &im.ref}, canvas);
    // Four blended draws, all resampled (see kMaxCodes10Resampled).
    Expect(canvas == TextureFormat::Rgba16F ? "blend 10-bit rgba16f" : "blend 10-bit rgb10a2",
           Compare(gpu, ref.px, 1023, canvas == TextureFormat::Rgb10A2), kMaxCodes10Resampled,
           kMinPsnr10);
  }
  dev.ReleaseTexture(tex);
}

TEST(ComposeGolden, ColourStageSdrGraphicsAndVideoOnPq) {
  GOLDEN_DEVICE_OR_SKIP();
  OutputColor out;
  out.primaries = h273::kPrimariesBt2020;
  out.transfer = h273::kTransferPq;
  out.matrix = h273::kMatrixBt2020Ncl;
  out.bitDepth = 10;
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  const TestImage im = MakeImage(24, 18);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  Scene s = BlendScene(p, ColorMatrix::Bt709, im, tex);
  s.output = out;
  ASSERT_TRUE(BuildColorStage(s.draws[0].source.color, out, {}, &s.draws[0].colour).ok);
  ASSERT_FALSE(s.draws[0].colour.identity) << "SDR BT.709 video on PQ BT.2020";
  for (size_t i = 1; i < s.draws.size(); ++i) {
    ASSERT_TRUE(BuildColorStage(ImageSourceColor(), out, {}, &s.draws[i].colour).ok);
  }
  const TextureFormat canvas = SelectCanvasFormat(dev.caps(), 10);
  Readout gpu;
  const Status st = RenderAndRead(dev, renderer, s, &up->binding, canvas, &gpu);
  dev.ReleaseTexture(tex);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  const reference::Image inter = ReferenceIntermediate(
      p, ColorMatrix::Bt709, Renderer::IntermediateFormat(dev.caps(), canvas, 8));
  const reference::Image ref = ReferenceRender(s, {&inter, &im.ref, &im.ref, &im.ref}, canvas);
  Expect("colour stage sdr on pq bt2020", Compare(gpu, ref.px, 1023, canvas == TextureFormat::Rgb10A2),
         kMaxCodes10Resampled, kMinPsnr10);
}

// --- E25 colour stages: tone mapping, keep-HDR, Log, LUTs ----------------------------------

namespace {

/** A 10-bit BT.2020 source read as `transfer` (and `log`), peak `peak`. */
SourceColor HdrSource(int transfer, LogCurve log = LogCurve::None, double peak = 0) {
  SourceColor s;
  s.primaries = h273::kPrimariesBt2020;
  s.transfer = transfer;
  s.matrix = h273::kMatrixBt2020Ncl;
  s.bitDepth = 10;
  s.layout = PlaneLayout::Msb16;
  s.log = log;
  s.peakNits = peak;
  return s;
}

OutputColor OutputOf(int primaries, int transfer, int bits) {
  OutputColor o;
  o.primaries = primaries;
  o.transfer = transfer;
  o.matrix = primaries == h273::kPrimariesBt2020 ? h273::kMatrixBt2020Ncl : h273::kMatrixBt709;
  o.bitDepth = bits;
  return o;
}

CubeLut MakeCube(int n, bool oneD) {
  CubeLut c;
  if (oneD) {
    c.size1d = n;
    for (int i = 0; i < n; ++i) {
      const double x = i / (n - 1.0);
      c.data1d.push_back(static_cast<float>(std::pow(x, 0.8)));
      c.data1d.push_back(static_cast<float>(std::pow(x, 0.95)));
      c.data1d.push_back(static_cast<float>(std::pow(x, 1.3)));
    }
    return c;
  }
  c.size3d = n;
  for (int b = 0; b < n; ++b)
    for (int g = 0; g < n; ++g)
      for (int r = 0; r < n; ++r) {
        const double R = r / (n - 1.0), G = g / (n - 1.0), B = b / (n - 1.0);
        const auto s = [](double x) { return x * x * (3 - 2 * x); };
        c.data3d.push_back(static_cast<float>(0.85 * s(R) + 0.15 * G));
        c.data3d.push_back(static_cast<float>(0.9 * s(G) + 0.1 * B));
        c.data3d.push_back(static_cast<float>(0.7 * s(B) + 0.2 * R));
      }
  return c;
}

struct StageCase {
  std::string name;
  SourceColor source;
  OutputColor output;
  int lut = 0;  // 0 none, 1 3D 33^3, 2 1D 1024, 3 3D 17^3 in a domain 0..4 (linear)
  LutInputSpace space = LutInputSpace::Rec709;
  double strength = 1.0;
};

}  // namespace

TEST(ComposeGolden, ColourStagesToneMapKeepHdrLogAndLuts) {
  GOLDEN_DEVICE_OR_SKIP();
  TextureFormat yf, cf;
  ASSERT_TRUE(SelectPlaneFormats(dev.caps(), 10, &yf, &cf).ok);
  const TestPlanes p = MakePlanes(kW, kH, 10, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt2020, yf == TextureFormat::R16Uint, &err);
  ASSERT_NE(up, nullptr) << err;
  LutTextures luts(&dev);
  auto l3 = luts.Upload(MakeCube(33, false));
  ASSERT_TRUE(l3.ok()) << l3.status.errorMessage;
  auto l1 = luts.Upload(MakeCube(1024, true));
  ASSERT_TRUE(l1.ok()) << l1.status.errorMessage;
  CubeLut lin = MakeCube(17, false);
  lin.domain3dMax = {4, 4, 4};
  auto ll = luts.Upload(lin);
  ASSERT_TRUE(ll.ok()) << ll.status.errorMessage;
  const OutputColor sdr = OutputOf(1, 1, 8);
  const OutputColor hlg = OutputOf(9, 18, 10);
  const OutputColor pq = OutputOf(9, 16, 10);
  SourceColor sdrSrc;
  sdrSrc.bitDepth = 10;
  sdrSrc.layout = PlaneLayout::Msb16;
  sdrSrc.matrix = h273::kMatrixBt2020Ncl;
  sdrSrc.primaries = h273::kPrimariesBt709;
  const std::vector<StageCase> cases = {
      {"pq1000 -> sdr", HdrSource(16), sdr},
      {"pq4000 -> sdr", HdrSource(16, LogCurve::None, 4000), sdr},
      {"hlg -> sdr", HdrSource(18), sdr},
      {"apple log -> sdr", HdrSource(1, LogCurve::AppleLog), sdr},
      {"pq4000 -> hlg", HdrSource(16, LogCurve::None, 4000), hlg},
      {"hlg -> pq", HdrSource(18), pq},
      {"apple log -> hlg", HdrSource(1, LogCurve::AppleLog), hlg},
      {"sdr + lut3d 33", sdrSrc, sdr, 1},
      {"sdr + lut1d 1024", sdrSrc, sdr, 2},
      {"sdr + lut3d half", sdrSrc, sdr, 1, LutInputSpace::Rec709, 0.5},
      {"hlg + lut3d -> sdr", HdrSource(18), sdr, 1},
      {"pq + lut3d -> pq (lift back)", HdrSource(16), pq, 1},
      {"hlg + linear lut -> hlg", HdrSource(18), hlg, 3, LutInputSpace::Linear},
      {"log signal lut -> sdr", HdrSource(18), sdr, 1, LutInputSpace::Source},
      {"apple log lut -> sdr", HdrSource(1, LogCurve::AppleLog), sdr, 1, LutInputSpace::AppleLog},
  };
  for (const StageCase& c : cases) {
    Scene s = VideoScene(kW, kH, p, ColorMatrix::Bt2020);
    s.output = c.output;
    s.draws[0].source.color = c.source;
    ColorOps ops;
    if (c.lut != 0) {
      const UploadedLut* u = c.lut == 1 ? l3.value : c.lut == 2 ? l1.value : ll.value;
      ops.lut = u->LookOf(c.strength, c.space);
    }
    const Status bs = BuildColorStage(c.source, c.output, ops, &s.draws[0].colour);
    ASSERT_TRUE(bs.ok) << c.name << ": " << bs.errorMessage;
    ASSERT_FALSE(s.draws[0].colour.identity) << c.name;
    const TextureFormat canvas =
        c.output.bitDepth > 8 ? SelectCanvasFormat(dev.caps(), 10) : TextureFormat::Rgba8;
    Readout gpu;
    const Status st = RenderAndRead(dev, renderer, s, &up->binding, canvas, &gpu);
    ASSERT_TRUE(st.ok) << c.name << ": " << st.errorMessage;
    const reference::Image inter = ReferenceIntermediate(
        p, ColorMatrix::Bt2020, Renderer::IntermediateFormat(dev.caps(), canvas, 10));
    const reference::Image ref = ReferenceRender(s, {&inter}, canvas);
    const bool deep = c.output.bitDepth > 8;
    const Diff diff = Compare(gpu, ref.px, deep ? 1023 : 255, canvas == TextureFormat::Rgb10A2);
    const bool hdrToSdr = !deep && IsHdrSource(c.source);
    if (hdrToSdr) {
      // HDR -> SDR: colours on the BT.709 edge of a BT.2020 source come out
      // with a channel near 0 that is the difference of much larger terms
      // (the 2020 -> 709 matrix); a tiny difference of the RGBA16F
      // intermediate between the GPU and the double reference is magnified
      // there by the PQ / HLG / Log decode and then by BT.1886's slope near
      // black (code 8 = 0.02 % of white). So a few such samples may be
      // several codes apart; every other sample is within 1 code. Measured:
      // Metal (filtered R16Unorm planes) up to 8 codes on 4 samples; GLES
      // without norm16 (R16UI planes, integer fetches: the A03) within 1.
      Expect("colour " + c.name, diff, 10.0, 55.0);
      EXPECT_LE(diff.overOne, static_cast<int>(gpu.v.size() / 200)) << c.name;
    } else {
      // Float shaders against the double reference through PQ / HLG / Log
      // curves (exponents up to 78): 2 codes at 8 bits, 3 at 10 bits.
      Expect("colour " + c.name, diff, deep ? 3.0 : 2.0, deep ? 50.0 : 44.0);
    }
  }
}

// --- Through the real SceneBuilder -------------------------------------------------------

namespace {

struct Clip {
  Timeline timeline;
  VideoSourceInfo info;
  Clip(int frames, int w, int h) {
    std::vector<SampleEntry> s(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i) {
      s[i].ptsUs = i * kF;
      s[i].dtsUs = s[i].ptsUs;
      s[i].flags = i == 0 ? kSampleKey : 0;
    }
    timeline.AssignImmutable(std::move(s));
    info.timeline = &timeline;
    info.width = w;
    info.height = h;
    info.displayWidth = w;
    info.displayHeight = h;
    info.nominalFps = {30, 1};
  }
};

Result<Scene> BuilderScene(CompositionInput in, int64_t tUs) {
  auto c = Composition::Prepare(std::move(in));
  if (!c.ok()) {
    Result<Scene> r;
    r.status = c.status;
    return r;
  }
  return c.value.SceneAt(tUs);
}

/** Renders a builder scene whose draws are the main video and image overlays. */
void CheckBuilderScene(GpuDevice& dev, Renderer& renderer, const Scene& s, const TestPlanes& p,
                       const FrameBinding& frame, const TestImage* overlay,
                       const std::string& name, double maxCodes = kMaxCodes8) {
  Readout gpu;
  const Status st = RenderAndRead(dev, renderer, s, &frame, TextureFormat::Rgba8, &gpu);
  ASSERT_TRUE(st.ok) << name << ": " << st.errorMessage;
  ASSERT_EQ(gpu.width, s.canvas.width);
  const reference::Image inter = ReferenceIntermediate(p, ColorMatrix::Bt709, TextureFormat::Rgba8);
  std::vector<const reference::Image*> sources;
  for (const Draw& d : s.draws) {
    sources.push_back(d.source.kind == DrawKind::Video ? &inter : &overlay->ref);
  }
  const reference::Image ref = ReferenceRender(s, sources, TextureFormat::Rgba8, &inter);
  Expect(name, Compare(gpu, ref.px, 255, true), maxCodes, kMinPsnr8);
}

}  // namespace

TEST(ComposeGolden, BuilderRotationAndMirror) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  for (int rot : {0, 90, 180, 270}) {
    for (bool mirror : {false, true}) {
      Clip clip(3, kW, kH);
      const bool quarter = rot == 90 || rot == 270;
      clip.info.displayWidth = quarter ? kH : kW;
      clip.info.displayHeight = quarter ? kW : kH;
      clip.info.transform.rotationDegrees = rot;
      clip.info.transform.mirrorHorizontal = mirror;
      CompositionInput in;
      in.main = clip.info;
      ASSERT_TRUE(BuildExportPlan({{0, 3 * kF}}, 0, clip.timeline.endUs(), &in.plan).ok);
      auto s = BuilderScene(std::move(in), kF);
      ASSERT_TRUE(s.ok()) << s.status.errorMessage;
      ASSERT_EQ(s.value.canvas.width, quarter ? kH : kW);
      CheckBuilderScene(dev, renderer, s.value, p, up->binding, nullptr,
                        "rotation " + std::to_string(rot) + (mirror ? " mirrored" : ""));
    }
  }
}

TEST(ComposeGolden, BuilderMaxSideScaling) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  for (int maxSide : {40, 50}) {
    Clip clip(3, kW, kH);
    CompositionInput in;
    in.main = clip.info;
    in.maxSide = maxSide;
    ASSERT_TRUE(BuildExportPlan({{0, 3 * kF}}, 0, clip.timeline.endUs(), &in.plan).ok);
    auto s = BuilderScene(std::move(in), 0);
    ASSERT_TRUE(s.ok()) << s.status.errorMessage;
    ASSERT_LE(std::max(s.value.canvas.width, s.value.canvas.height), maxSide);
    CheckBuilderScene(dev, renderer, s.value, p, up->binding, nullptr,
                      "maxSide " + std::to_string(maxSide) + " (" +
                          std::to_string(s.value.canvas.width) + "x" +
                          std::to_string(s.value.canvas.height) + ")");
  }
}

TEST(ComposeGolden, BuilderOverlayAndBlank) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  const TestImage im = MakeImage(16, 10);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  Clip clip(4, kW, kH);
  CompositionInput in;
  in.main = clip.info;
  ASSERT_TRUE(BuildExportPlan({{0, 2 * kF}, ExportRange::Blank(2 * kF)}, 0,
                              clip.timeline.endUs(), &in.plan)
                  .ok);
  OverlayInput o;
  o.spec.imagePath = "unused.png";
  o.spec.fromUs = 0;
  o.spec.toUs = 2 * kF;
  o.spec.x = 0.1;
  o.spec.y = 0.2;
  o.spec.w = 0.55;
  o.spec.h = 0.4;
  o.spec.opacity = 0.7;
  o.image.kind = DrawKind::Image;
  o.image.width = im.width;
  o.image.height = im.height;
  o.image.texture = tex;
  o.image.alpha = AlphaMode::Premultiplied;
  o.image.color = ImageSourceColor();
  in.overlays.push_back(o);
  auto c = Composition::Prepare(std::move(in));
  ASSERT_TRUE(c.ok()) << c.status.errorMessage;
  auto withOverlay = c.value.SceneAt(kF);
  ASSERT_TRUE(withOverlay.ok());
  ASSERT_EQ(withOverlay.value.draws.size(), 2u) << "the video and the overlay";
  CheckBuilderScene(dev, renderer, withOverlay.value, p, up->binding, &im, "e3 overlay");
  auto blank = c.value.SceneAt(3 * kF);
  ASSERT_TRUE(blank.ok());
  ASSERT_TRUE(blank.value.blank);
  ASSERT_TRUE(blank.value.draws.empty());
  CheckBuilderScene(dev, renderer, blank.value, p, up->binding, &im, "blank");
  dev.ReleaseTexture(tex);
}

// E23: fit and crop on every canvas preset, and the blur background, on the
// device against the reference (`BlurPlan` pipeline, every pass rounded).
TEST(ComposeGolden, BuilderFramingEveryPresetFitAndCrop) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  struct Preset {
    const char* name;
    int w;
    int h;
  };
  const Preset presets[] = {{"9:16", 1080, 1920}, {"1:1", 1080, 1080}, {"4:5", 1080, 1350},
                            {"16:9", 1920, 1080}};
  for (const Preset& pr : presets) {
    for (int rot : {0, 90, 180, 270}) {
      for (Fit fit : {Fit::Fill, Fit::Contain}) {
        for (bool crop : {false, true}) {
          Clip clip(3, kW, kH);
          const bool quarter = rot == 90 || rot == 270;
          clip.info.displayWidth = quarter ? kH : kW;
          clip.info.displayHeight = quarter ? kW : kH;
          clip.info.transform.rotationDegrees = rot;
          clip.info.transform.mirrorHorizontal = rot == 270;
          CompositionInput in;
          in.main = clip.info;
          ASSERT_TRUE(BuildExportPlan({{0, 3 * kF}}, 0, clip.timeline.endUs(), &in.plan).ok);
          in.canvas.width = pr.w;
          in.canvas.height = pr.h;
          in.canvas.color = {0.2, 0.5, 0.8};
          in.maxSide = 96;
          in.looks.resize(1);
          in.looks[0].fit = fit;
          if (crop) {
            in.looks[0].crop = CropSpec{0.3, 0.7, 1.8};
          }
          auto s = BuilderScene(std::move(in), 0);
          ASSERT_TRUE(s.ok()) << s.status.errorMessage;
          CheckBuilderScene(dev, renderer, s.value, p, up->binding, nullptr,
                            std::string("framing ") + pr.name + " rot " + std::to_string(rot) +
                                (fit == Fit::Fill ? " fill" : " fit") + (crop ? " crop" : ""));
        }
      }
    }
  }
}

TEST(ComposeGolden, BuilderBlurBackground) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  struct Case {
    int cw;
    int ch;
    double radius;
    int rot;
    int maxSide;
  };
  // Radii of one to three halvings, a portrait and a square canvas, a rotated source.
  const Case cases[] = {{1080, 1920, 12, 0, 192}, {1080, 1920, 60, 0, 256},
                        {1080, 1080, 200, 0, 128}, {1080, 1920, 40, 90, 192},
                        {1920, 1080, 30, 180, 192}};
  for (const Case& c : cases) {
    Clip clip(3, kW, kH);
    const bool quarter = c.rot == 90 || c.rot == 270;
    clip.info.displayWidth = quarter ? kH : kW;
    clip.info.displayHeight = quarter ? kW : kH;
    clip.info.transform.rotationDegrees = c.rot;
    CompositionInput in;
    in.main = clip.info;
    ASSERT_TRUE(BuildExportPlan({{0, 3 * kF}}, 0, clip.timeline.endUs(), &in.plan).ok);
    in.canvas.width = c.cw;
    in.canvas.height = c.ch;
    in.canvas.background = BackgroundKind::Blur;
    in.canvas.blurRadius = c.radius;
    in.maxSide = c.maxSide;
    in.looks.resize(1);
    in.looks[0].fit = Fit::Contain;
    auto s = BuilderScene(std::move(in), 0);
    ASSERT_TRUE(s.ok()) << s.status.errorMessage;
    ASSERT_EQ(s.value.canvas.background.kind, BackgroundKind::Blur);
    // Each halving is a bilinear copy rounded to 8 bits, and the hardware
    // filters with 8-bit weights: the long chains (sigma 100 and up, five or
    // six halvings) drift by up to two codes on a few pixels.
    CheckBuilderScene(dev, renderer, s.value, p, up->binding, nullptr,
                      "blur " + std::to_string(c.cw) + "x" + std::to_string(c.ch) + " r" +
                          std::to_string(static_cast<int>(c.radius)) + " rot " +
                          std::to_string(c.rot),
                      c.radius >= 100 ? 2.0 : kMaxCodes8);
  }
}

// --- E24 layers through the real SceneBuilder ----------------------------------------------

namespace {

/** A video source of its own planes for a multi-source golden. */
struct GoldenSource {
  TestPlanes planes;
  std::unique_ptr<UploadedPlanes> up;
  reference::Image inter;
  Timeline timeline;
  VideoSourceInfo info;
};

std::unique_ptr<GoldenSource> MakeSource(GpuDevice& dev, int w, int h, int frames, int rotation,
                                         std::string* err) {
  auto s = std::make_unique<GoldenSource>();
  s->planes = MakePlanes(w, h, 8, ColorRange::Limited);
  s->up = UploadPlanes(dev, s->planes, ColorMatrix::Bt709, false, err);
  if (!s->up) return nullptr;
  s->inter = ReferenceIntermediate(s->planes, ColorMatrix::Bt709, TextureFormat::Rgba8);
  std::vector<SampleEntry> samples(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    samples[i].ptsUs = i * kF;
    samples[i].dtsUs = samples[i].ptsUs;
    samples[i].flags = i == 0 ? kSampleKey : 0;
  }
  s->timeline.AssignImmutable(std::move(samples));
  s->info.timeline = &s->timeline;
  s->info.width = w;
  s->info.height = h;
  const bool q = rotation == 90 || rotation == 270;
  s->info.displayWidth = q ? h : w;
  s->info.displayHeight = q ? w : h;
  s->info.transform.rotationDegrees = rotation;
  s->info.nominalFps = {30, 1};
  s->info.color.matrix = MatrixCodeOf(ColorMatrix::Bt709);
  s->info.color.range = ColorRange::Limited;
  return s;
}

VideoSourceInfo ImageSource(const TestImage& im, uint32_t tex) {
  VideoSourceInfo s;
  s.width = im.width;
  s.height = im.height;
  s.displayWidth = im.width;
  s.displayHeight = im.height;
  SourceRef r;
  r.kind = DrawKind::Image;
  r.width = im.width;
  r.height = im.height;
  r.texture = tex;
  r.alpha = AlphaMode::Premultiplied;
  r.color = ImageSourceColor();
  s.image = r;
  return s;
}

/**
 * Renders a scene of several sources: video draws bind the planes of their
 * source (`videos[sourceIndex]`), image draws sample their texture, and the
 * reference takes each draw's own picture.
 */
void CheckSourcesScene(GpuDevice& dev, Renderer& renderer, const Scene& s,
                       const std::map<int, GoldenSource*>& videos,
                       const std::map<uint32_t, const TestImage*>& images,
                       const std::string& name, Readout* keep = nullptr) {
  Readout gpu;
  auto canvas = renderer.CreateTarget(s.canvas.width, s.canvas.height, TextureFormat::Rgba8);
  ASSERT_TRUE(canvas.ok()) << name;
  Status st = renderer.Render(
      s,
      [&](const Draw& d) -> const FrameBinding* {
        auto it = videos.find(d.source.sourceIndex);
        return it == videos.end() ? nullptr : &it->second->up->binding;
      },
      canvas.value);
  if (st.ok) st = ReadTarget(dev, canvas.value, &gpu);
  renderer.ReleaseTarget(&canvas.value);
  ASSERT_TRUE(st.ok) << name << ": " << st.errorMessage;
  std::vector<const reference::Image*> sources;
  for (const Draw& d : s.draws) {
    if (d.source.kind == DrawKind::Video) {
      sources.push_back(&videos.at(d.source.sourceIndex)->inter);
    } else {
      sources.push_back(&images.at(d.source.texture)->ref);
    }
  }
  const reference::Image ref = ReferenceRender(s, sources, TextureFormat::Rgba8);
  Expect(name, Compare(gpu, ref.px, 255, true), kMaxCodes8, kMinPsnr8);
  if (keep != nullptr) *keep = gpu;
}

}  // namespace

// z-order across layers of three sources and an image, anti-aliased rounded and
// circle masks, a border, opacity, rotation (also on a rotated source), over a
// framed main picture; then the same composition at a smaller maxSide.
TEST(ComposeGolden, BuilderLayersZOrderMasksBorderOpacityRotation) {
  GOLDEN_DEVICE_OR_SKIP();
  std::string err;
  auto main = MakeSource(dev, kW, kH, 3, 0, &err);
  ASSERT_NE(main, nullptr) << err;
  auto cam = MakeSource(dev, 48, 36, 3, 0, &err);
  ASSERT_NE(cam, nullptr) << err;
  auto phone = MakeSource(dev, 40, 24, 3, 90, &err);
  ASSERT_NE(phone, nullptr) << err;
  const TestImage im = MakeImage(30, 20);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  for (int maxSide : {0, 72}) {
    CompositionInput in;
    in.main = main->info;
    in.sources = {cam->info, phone->info, ImageSource(im, tex)};
    in.canvas.width = 120;
    in.canvas.height = 80;
    in.canvas.color = {0.1, 0.2, 0.3};
    in.maxSide = maxSide;
    ASSERT_TRUE(BuildCompositionPlan({{0, 3 * kF}},
                                     {{0, main->timeline.endUs(), false},
                                      {0, cam->timeline.endUs(), false},
                                      {0, phone->timeline.endUs(), false},
                                      {0, 0, true}},
                                     &in.plan)
                    .ok);
    LayerInput a;  // the camera: rounded, bordered, rotated, on top
    a.sourceIndex = 1;
    a.fromUs = 0;
    a.toUs = 3 * kF;
    a.cx = 0.62;
    a.cy = 0.45;
    a.w = 0.42;
    a.rotationDeg = 25;
    a.shape = LayerShape::Round;
    a.cornerRadius = 0.25;
    a.borderWidth = 0.04;
    a.borderColor = {1.0, 0.85, 0.1, 0.9};
    a.z = 3;
    LayerInput b;  // the rotated phone clip: a circle with a border, translucent, under `a`
    b.sourceIndex = 2;
    b.fromUs = 0;
    b.toUs = 3 * kF;
    b.cx = 0.42;
    b.cy = 0.55;
    b.w = 0.35;
    b.shape = LayerShape::Circle;
    b.borderWidth = 0.03;
    b.borderColor = {0.2, 1.0, 0.4, 1.0};
    b.opacity = 0.8;
    b.z = 1;
    LayerInput c;  // the image with its own alpha at 60 %, straight, lowest
    c.sourceIndex = 3;
    c.fromUs = 0;
    c.toUs = 3 * kF;
    c.cx = 0.3;
    c.cy = 0.35;
    c.w = 0.5;
    c.opacity = 0.6;
    c.z = -1;
    in.layers = {a, b, c};
    auto s = BuilderScene(std::move(in), kF);
    ASSERT_TRUE(s.ok()) << s.status.errorMessage;
    ASSERT_EQ(s.value.draws.size(), 4u);
    EXPECT_EQ(s.value.draws[1].source.kind, DrawKind::Image) << "z -1 first";
    EXPECT_EQ(s.value.draws[3].source.sourceIndex, 1) << "z 3 last";
    CheckSourcesScene(dev, renderer, s.value, {{0, main.get()}, {1, cam.get()}, {2, phone.get()}},
                      {{tex, &im}}, "layers maxSide " + std::to_string(maxSide));
  }
  dev.ReleaseTexture(tex);
}

// A grid of straight layers (3 x 2 on a 100 x 74 canvas: the column edges
// fall inside pixels) meets on whole pixels: no background shows between the
// tiles and none overlaps.
TEST(ComposeGolden, BuilderLayerGridMeetsWithoutSeams) {
  GOLDEN_DEVICE_OR_SKIP();
  std::string err;
  auto main = MakeSource(dev, kW, kH, 3, 0, &err);
  ASSERT_NE(main, nullptr) << err;
  std::vector<std::unique_ptr<GoldenSource>> tiles;
  for (int i = 0; i < 6; ++i) {
    tiles.push_back(MakeSource(dev, 32 + 8 * i, 18 + 6 * i, 3, 0, &err));
    ASSERT_NE(tiles.back(), nullptr) << err;
  }
  CompositionInput in;
  in.main = main->info;
  in.canvas.width = 101;  // made even: 100 x 74
  in.canvas.height = 75;
  in.canvas.color = {1.0, 0.0, 1.0};
  std::vector<PlanSourceBounds> bounds = {{0, main->timeline.endUs(), false}};
  for (auto& t : tiles) {
    in.sources.push_back(t->info);
    bounds.push_back({0, t->timeline.endUs(), false});
  }
  ASSERT_TRUE(BuildCompositionPlan({ExportRange::Blank(3 * kF)}, bounds, &in.plan).ok);
  // Each tile is a sixth of the canvas; the crop gives every source the tile's aspect.
  const double tileAspect = (74.0 / 2) / (100.0 / 3);
  for (int i = 0; i < 6; ++i) {
    LayerInput l;
    l.sourceIndex = i + 1;
    l.fromUs = 0;
    l.toUs = 3 * kF;
    l.cx = (1 + 2 * (i % 3)) / 6.0;
    l.cy = (i / 3 == 0) ? 0.25 : 0.75;
    l.w = 1.0 / 3.0;
    const double srcAspect = static_cast<double>(tiles[i]->info.height) / tiles[i]->info.width;
    const double r = tileAspect / srcAspect;  // crop h / crop w
    l.crop = RectD{0, 0, std::min(1.0, 1.0 / r), std::min(1.0, r)};
    in.layers.push_back(l);
  }
  auto s = BuilderScene(std::move(in), 0);
  ASSERT_TRUE(s.ok()) << s.status.errorMessage;
  ASSERT_EQ(s.value.canvas.width, 100);
  ASSERT_EQ(s.value.canvas.height, 74);
  std::map<int, GoldenSource*> videos;
  for (int i = 0; i < 6; ++i) videos[i + 1] = tiles[i].get();
  Readout gpu;
  CheckSourcesScene(dev, renderer, s.value, videos, {}, "grid 3x2", &gpu);
  // Every pixel is a tile's, never the magenta background.
  int bare = 0;
  for (int y = 0; y < gpu.height; ++y) {
    for (int x = 0; x < gpu.width; ++x) {
      const bool magenta =
          gpu.At(x, y, 0) > 0.95 && gpu.At(x, y, 1) < 0.05 && gpu.At(x, y, 2) > 0.95;
      if (magenta) ++bare;
    }
  }
  EXPECT_EQ(bare, 0) << "background showing between tiles";
  // Neighbouring boxes share their edge exactly.
  for (int i = 0; i + 1 < 6; ++i) {
    if (i % 3 == 2) continue;
    const Draw& a = s.value.draws[static_cast<size_t>(i)];
    const Draw& b = s.value.draws[static_cast<size_t>(i + 1)];
    EXPECT_DOUBLE_EQ(a.dst.cx + a.dst.width / 2, b.dst.cx - b.dst.width / 2) << "tile " << i;
  }
}

// E16: a still segment fills the canvas with its image like a clip segment.
TEST(ComposeGolden, BuilderStillSegment) {
  GOLDEN_DEVICE_OR_SKIP();
  std::string err;
  auto main = MakeSource(dev, kW, kH, 3, 0, &err);
  ASSERT_NE(main, nullptr) << err;
  const TestImage im = MakeImage(40, 30);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  CompositionInput in;
  in.main = main->info;
  in.sources = {ImageSource(im, tex)};
  ASSERT_TRUE(BuildCompositionPlan({ExportRange::Still(1, 3 * kF), {0, 3 * kF}},
                                   {{0, main->timeline.endUs(), false}, {0, 0, true}}, &in.plan)
                  .ok);
  auto s = BuilderScene(std::move(in), kF);
  ASSERT_TRUE(s.ok()) << s.status.errorMessage;
  ASSERT_EQ(s.value.draws.size(), 1u);
  EXPECT_EQ(s.value.draws[0].source.kind, DrawKind::Image);
  CheckSourcesScene(dev, renderer, s.value, {{0, main.get()}}, {{tex, &im}}, "still segment");
  dev.ReleaseTexture(tex);
}

// --- to_output ------------------------------------------------------------------------------

namespace {

reference::Image CanvasImage(const Readout& r) {
  reference::Image img(r.width, r.height);
  for (int y = 0; y < r.height; ++y) {
    for (int x = 0; x < r.width; ++x) {
      img.Set(x, y, {r.At(x, y, 0), r.At(x, y, 1), r.At(x, y, 2), r.At(x, y, 3)});
    }
  }
  return img;
}

}  // namespace

TEST(ComposeGolden, ToOutputPlanesAndRgba) {
  GOLDEN_DEVICE_OR_SKIP();
  const TestPlanes p = MakePlanes(kW, kH, 8, ColorRange::Limited);
  std::string err;
  auto up = UploadPlanes(dev, p, ColorMatrix::Bt709, false, &err);
  ASSERT_NE(up, nullptr) << err;
  const TestImage im = MakeImage(24, 18);
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  const Scene s = BlendScene(p, ColorMatrix::Bt709, im, tex);
  TargetTexture canvas;
  Readout canvasRead;
  Status st = RenderAndRead(dev, renderer, s, &up->binding, TextureFormat::Rgba8, &canvasRead,
                            &canvas);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  // to_output reads the stored canvas, so its reference starts from the readback.
  const reference::Image canvasRef = CanvasImage(canvasRead);
  struct Out {
    int matrix;
    ColorRange range;
    int bits;
    const char* name;
  };
  std::vector<Out> outs = {{h273::kMatrixBt709, ColorRange::Limited, 8, "nv12 bt709 limited"},
                           {h273::kMatrixBt601, ColorRange::Full, 8, "nv12 bt601 full"},
                           {h273::kMatrixBt2020Ncl, ColorRange::Limited, 8, "nv12 bt2020 limited"}};
  const bool norm16Targets = dev.caps().backend == Backend::Metal || dev.caps().textureNorm16;
  if (norm16Targets) {
    outs.push_back({h273::kMatrixBt2020Ncl, ColorRange::Limited, 10, "p010 bt2020 limited"});
  } else {
    std::printf("GOLDEN %-44s skipped: R16 / RG16 not renderable here\n", "p010 bt2020 limited");
  }
  for (const Out& o : outs) {
    OutputColor oc;
    oc.matrix = o.matrix;
    oc.range = o.range;
    oc.bitDepth = o.bits;
    const bool deep = o.bits > 8;
    auto y = renderer.CreateTarget(s.canvas.width, s.canvas.height,
                                   deep ? TextureFormat::R16 : TextureFormat::R8);
    auto uv = renderer.CreateTarget(s.canvas.width / 2, s.canvas.height / 2,
                                    deep ? TextureFormat::Rg16 : TextureFormat::Rg8);
    ASSERT_TRUE(y.ok() && uv.ok()) << y.status.errorMessage << uv.status.errorMessage;
    st = renderer.ToOutputPlanes(canvas, oc, y.value, uv.value);
    ASSERT_TRUE(st.ok) << st.errorMessage;
    Readout gy, guv;
    ASSERT_TRUE(ReadTarget(dev, y.value, &gy).ok);
    ASSERT_TRUE(ReadTarget(dev, uv.value, &guv).ok);
    renderer.ReleaseTarget(&y.value);
    renderer.ReleaseTarget(&uv.value);
    YuvPlaneFormat pf;
    pf.matrix = o.matrix;
    pf.range = o.range;
    pf.bitDepth = o.bits;
    pf.layout = deep ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
    RgbToYuvParams params;
    ASSERT_TRUE(MakeRgbToYuv(pf, &params));
    const reference::Planes ref = reference::ToOutput(canvasRef, params);
    if (deep) {
      // MSB-aligned codes: compare in 10-bit codes (sample * 65535 / 64).
      for (auto* r : {&gy, &guv}) {
        for (double& v : r->v) {
          v = v * 65535.0 / 64.0 / 1023.0;
        }
      }
      std::vector<double> ry(ref.y), ruv(ref.uv);
      for (double& v : ry) v = v * 65535.0 / 64.0 / 1023.0;
      for (double& v : ruv) v = v * 65535.0 / 64.0 / 1023.0;
      Expect(std::string(o.name) + " Y", Compare(gy, ry, 1023, true), kMaxCodes10, kMinPsnr10);
      Expect(std::string(o.name) + " CbCr", Compare(guv, ruv, 1023, true), kMaxCodes10,
             kMinPsnr10);
    } else {
      Expect(std::string(o.name) + " Y", Compare(gy, ref.y, 255, true), kMaxCodes8, kMinPsnr8);
      Expect(std::string(o.name) + " CbCr", Compare(guv, ref.uv, 255, true), kMaxCodes8,
             kMinPsnr8);
    }
  }
  auto rgba = renderer.CreateTarget(s.canvas.width, s.canvas.height, TextureFormat::Rgba8);
  ASSERT_TRUE(rgba.ok());
  ASSERT_TRUE(renderer.ToOutputRgba(canvas, Identity3(), rgba.value).ok);
  Readout grgba;
  ASSERT_TRUE(ReadTarget(dev, rgba.value, &grgba).ok);
  renderer.ReleaseTarget(&rgba.value);
  std::vector<double> want = canvasRead.v;
  for (size_t i = 3; i < want.size(); i += 4) {
    want[i] = 1.0;  // to_output RGBA is opaque
  }
  Expect("to_output rgba identity", Compare(grgba, want, 255, true), kMaxCodes8, kMinPsnr8);

  // G4: the probed encoder compensation, rgb' = m * rgb + bias, clamped by the target.
  const Mat3 m = {0.92, 0.05, 0.03, -0.04, 1.02, 0.02, 0.01, -0.06, 1.05};
  const Vec3 bias = {0.03, -0.02, 0.01};
  auto comp = renderer.CreateTarget(s.canvas.width, s.canvas.height, TextureFormat::Rgba8);
  ASSERT_TRUE(comp.ok());
  ASSERT_TRUE(renderer.ToOutputRgba(canvas, m, bias, comp.value).ok);
  Readout gcomp;
  ASSERT_TRUE(ReadTarget(dev, comp.value, &gcomp).ok);
  renderer.ReleaseTarget(&comp.value);
  std::vector<double> wantComp = canvasRead.v;
  for (size_t i = 0; i + 3 < wantComp.size(); i += 4) {
    const Vec3 rgb = {std::clamp(canvasRead.v[i], 0.0, 1.0), std::clamp(canvasRead.v[i + 1], 0.0, 1.0),
                      std::clamp(canvasRead.v[i + 2], 0.0, 1.0)};
    const Vec3 o = Multiply(m, rgb);
    for (int k = 0; k < 3; ++k) wantComp[i + k] = std::clamp(o[k] + bias[k], 0.0, 1.0);
    wantComp[i + 3] = 1.0;
  }
  Expect("to_output rgba compensated", Compare(gcomp, wantComp, 255, true), kMaxCodes8,
         kMinPsnr8);
  renderer.ReleaseTarget(&canvas);
  dev.ReleaseTexture(tex);
}

// --- Device contract --------------------------------------------------------------------------

TEST(ComposeGolden, ReadbackIsAsynchronousUntilItsFence) {
  GOLDEN_DEVICE_OR_SKIP();
  auto t = renderer.CreateTarget(8, 4, TextureFormat::Rgba8);
  ASSERT_TRUE(t.ok());
  const ClearColor red{1, 0, 0, 1};
  ASSERT_TRUE(dev.BeginPass(t.value.target, &red).ok);
  ASSERT_TRUE(dev.EndPass().ok);
  auto rb = dev.RequestReadback(t.value.target, {2, 1, 4, 2});
  ASSERT_TRUE(rb.ok()) << rb.status.errorMessage;
  std::vector<uint8_t> px(4 * 2 * 4, 0);
  const Status early = dev.ReadPixels(rb.value, px.data(), 16);
  EXPECT_FALSE(early.ok) << "not submitted yet";
  EXPECT_EQ(early.errorCode, kErrTryAgain);
  auto fence = dev.Submit();
  ASSERT_TRUE(fence.ok());
  ASSERT_TRUE(dev.Wait(fence.value, 10'000'000).ok);
  EXPECT_TRUE(dev.IsComplete(fence.value));
  ASSERT_TRUE(dev.ReadPixels(rb.value, px.data(), 16).ok);
  for (size_t i = 0; i < px.size(); i += 4) {
    EXPECT_EQ(px[i], 255);
    EXPECT_EQ(px[i + 1], 0);
    EXPECT_EQ(px[i + 3], 255);
  }
  renderer.ReleaseTarget(&t.value);
}

TEST(ComposeGolden, RowZeroIsTheTopRowEverywhere) {
  GOLDEN_DEVICE_OR_SKIP();
  // A 2x4 image with distinct rows, drawn 1:1: the readback must keep its order
  // (an upload, draw or readback flip on one side shows up here first).
  TestImage im;
  im.width = 2;
  im.height = 4;
  im.rgba = {10, 0, 0, 255, 10, 0, 0, 255, 60, 0, 0, 255, 60, 0, 0, 255,
             110, 0, 0, 255, 110, 0, 0, 255, 200, 0, 0, 255, 200, 0, 0, 255};
  const uint32_t tex = UploadImage(dev, im);
  ASSERT_NE(tex, 0u);
  Scene s;
  s.canvas.width = 2;
  s.canvas.height = 4;
  Draw d;
  d.source.kind = DrawKind::Image;
  d.source.width = 2;
  d.source.height = 4;
  d.source.alpha = AlphaMode::Premultiplied;
  d.source.texture = tex;
  d.srcRect = {0, 0, 2, 4};
  d.dst = {1, 2, 2, 4, 0, false};
  s.draws.push_back(d);
  Readout gpu;
  ASSERT_TRUE(RenderAndRead(dev, renderer, s, nullptr, TextureFormat::Rgba8, &gpu).ok);
  dev.ReleaseTexture(tex);
  for (int y = 0; y < 4; ++y) {
    EXPECT_EQ(std::lround(gpu.At(0, y, 0) * 255), im.rgba[y * 8]) << "row " << y;
  }
}
