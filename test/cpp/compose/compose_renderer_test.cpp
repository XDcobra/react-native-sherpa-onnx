// Renderer pass structure against the recording fake device: one input pass per
// distinct frame, one canvas pass with every draw, cached pipelines, reused
// intermediates, the integer-plane program, and the cases that must fail
// rather than draw something else. Pixels: the GPU golden tests.

#include "compose/Renderer.h"
#include "fake_gpu_device.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using sherpa_onnx::video::compose::test::FakeGpuDevice;

namespace {

uint32_t Tex(FakeGpuDevice& dev, TextureFormat f, int w, int h) {
  TextureDesc d;
  d.format = f;
  d.width = w;
  d.height = h;
  return dev.CreateTexture(d).value;
}

Draw VideoDraw(int w, int h) {
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.width = w;
  d.source.height = h;
  d.srcRect = {0, 0, static_cast<double>(w), static_cast<double>(h)};
  d.dst = {w / 2.0, h / 2.0, static_cast<double>(w), static_cast<double>(h), 0, false};
  return d;
}

int Count(const std::vector<std::string>& log, const std::string& prefix) {
  int n = 0;
  for (const auto& l : log) {
    n += l.rfind(prefix, 0) == 0 ? 1 : 0;
  }
  return n;
}

}  // namespace

TEST(ComposeRenderer, OneInputPassPerFrameThenOneCanvasPass) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  FrameBinding f;
  f.planes[0] = Tex(dev, TextureFormat::R8, 16, 8);
  f.planes[1] = Tex(dev, TextureFormat::Rg8, 8, 4);
  f.planeCount = 2;
  Scene s;
  s.canvas.width = 32;
  s.canvas.height = 16;
  s.draws.push_back(VideoDraw(16, 8));
  s.draws.push_back(VideoDraw(16, 8));  // the same frame twice (a layer of the clip)
  Draw img;
  img.source.kind = DrawKind::Image;
  img.source.width = 4;
  img.source.height = 4;
  img.source.texture = Tex(dev, TextureFormat::Rgba8, 4, 4);
  img.srcRect = {0, 0, 4, 4};
  img.dst = {8, 8, 4, 4, 0, false};
  s.draws.push_back(img);
  auto canvas = r.CreateTarget(32, 16, TextureFormat::Rgba8);
  ASSERT_TRUE(canvas.ok());
  dev.log.clear();
  ASSERT_TRUE(r.Render(s, [&](const Draw&) { return &f; }, canvas.value).ok)
      << (dev.errors.empty() ? "" : dev.errors.back());
  EXPECT_EQ(Count(dev.log, "pass "), 2) << "one input pass, one canvas pass";
  EXPECT_EQ(Count(dev.log, "draw "), 4) << "input quad + three draws";
  EXPECT_EQ(dev.log.back().rfind("draw ", 0), 0u);
  const int pipelines = dev.pipelinesCreated;
  EXPECT_EQ(pipelines, 2) << "yuv_to_rgb + draw";
  EXPECT_EQ(r.pooledIntermediates(), 1u);
  ASSERT_TRUE(r.Render(s, [&](const Draw&) { return &f; }, canvas.value).ok);
  EXPECT_EQ(dev.pipelinesCreated, pipelines) << "pipelines are cached";
  EXPECT_EQ(r.pooledIntermediates(), 1u) << "the intermediate is reused";
  EXPECT_TRUE(dev.errors.empty());
}

TEST(ComposeRenderer, IntegerPlanesUseTheUintProgram) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  FrameBinding f;
  f.planes[0] = Tex(dev, TextureFormat::R16Uint, 16, 8);
  f.planes[1] = Tex(dev, TextureFormat::Rg16Uint, 8, 4);
  f.planeCount = 2;
  f.integerPlanes = true;
  f.bitDepth = 10;
  f.layout = PlaneLayout::Msb16;
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.draws.push_back(VideoDraw(16, 8));
  auto canvas = r.CreateTarget(16, 8, TextureFormat::Rgb10A2);
  ASSERT_TRUE(canvas.ok());
  ASSERT_TRUE(r.Render(s, [&](const Draw&) { return &f; }, canvas.value).ok);
  bool sawUint = false;
  for (const auto& l : dev.log) {
    if (l.rfind("draw ", 0) == 0) {
      const uint32_t p = static_cast<uint32_t>(std::stoul(l.substr(5)));
      sawUint |= dev.programOf(p) == ShaderProgram::YuvToRgbUint;
    }
  }
  EXPECT_TRUE(sawUint);
}

TEST(ComposeRenderer, IntermediateFormatKeepsTenBitSources) {
  GpuCaps metal;
  metal.backend = Backend::Metal;
  GpuCaps es30;
  es30.backend = Backend::Gles3;
  es30.glesVersion = 30;
  EXPECT_EQ(Renderer::IntermediateFormat(metal, TextureFormat::Rgba8, 8), TextureFormat::Rgba8);
  EXPECT_EQ(Renderer::IntermediateFormat(metal, TextureFormat::Rgba8, 10),
            TextureFormat::Rgba16F);
  EXPECT_EQ(Renderer::IntermediateFormat(es30, TextureFormat::Rgba8, 10), TextureFormat::Rgba8)
      << "no renderable half float on plain ES 3.0";
  EXPECT_EQ(Renderer::IntermediateFormat(es30, TextureFormat::Rgb10A2, 10),
            TextureFormat::Rgb10A2);
}

TEST(ComposeRenderer, UnsupportedInputsFailInsteadOfDrawing) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  auto canvas = r.CreateTarget(16, 8, TextureFormat::Rgba8);
  ASSERT_TRUE(canvas.ok());
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.draws.push_back(VideoDraw(16, 8));
  Status st = r.Render(s, [](const Draw&) { return nullptr; }, canvas.value);
  EXPECT_FALSE(st.ok) << "a video draw without a frame";
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);

  Scene blur;
  blur.canvas.width = 16;
  blur.canvas.height = 8;
  blur.canvas.background.kind = BackgroundKind::Blur;
  EXPECT_FALSE(r.Render(blur, nullptr, canvas.value).ok) << "E23";

  Scene text;
  text.canvas.width = 16;
  text.canvas.height = 8;
  Draw t;
  t.source.kind = DrawKind::Text;
  t.dst = {8, 4, 4, 4, 0, false};
  t.srcRect = {0, 0, 4, 4};
  text.draws.push_back(t);
  EXPECT_FALSE(r.Render(text, nullptr, canvas.value).ok) << "E26";

  Scene wrong;
  wrong.canvas.width = 8;
  wrong.canvas.height = 8;
  EXPECT_FALSE(r.Render(wrong, nullptr, canvas.value).ok) << "canvas size mismatch";

  auto y = r.CreateTarget(16, 8, TextureFormat::R8);
  auto uv = r.CreateTarget(16, 8, TextureFormat::Rg8);
  OutputColor oc;
  EXPECT_FALSE(r.ToOutputPlanes(canvas.value, oc, y.value, uv.value).ok)
      << "CbCr must be half size";
}

TEST(ComposeRenderer, BlankSceneClearsToTheBackgroundOnly) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  auto canvas = r.CreateTarget(16, 8, TextureFormat::Rgba8);
  ASSERT_TRUE(canvas.ok());
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.blank = true;
  s.canvas.background.color = {0.5, 0.25, 0, 0.5};
  dev.log.clear();
  ASSERT_TRUE(r.Render(s, nullptr, canvas.value).ok);
  EXPECT_EQ(Count(dev.log, "pass "), 1);
  EXPECT_EQ(Count(dev.log, "draw "), 0);
  auto rb = dev.RequestReadback(canvas.value.target, {0, 0, 1, 1});
  auto fence = dev.Submit();
  dev.CompleteUpTo(fence.value);
  uint8_t px[4];
  ASSERT_TRUE(dev.ReadPixels(rb.value, px, 4).ok);
  EXPECT_EQ(px[0], 64) << "premultiplied clear";
  EXPECT_EQ(px[1], 32);
  EXPECT_EQ(px[3], 128);
}

TEST(ComposeRenderer, IdentitySceneIsOneFrameShownAsItIs) {
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.draws.push_back(VideoDraw(16, 8));
  EXPECT_TRUE(Renderer::IsIdentityScene(s));

  auto with = [&](auto change) {
    Scene c = s;
    change(c);
    return Renderer::IsIdentityScene(c);
  };
  EXPECT_FALSE(with([](Scene& c) { c.draws.push_back(VideoDraw(16, 8)); })) << "two draws";
  EXPECT_FALSE(with([](Scene& c) { c.draws.clear(); })) << "no draw";
  EXPECT_FALSE(with([](Scene& c) { c.canvas.width = 32; })) << "framed on a larger canvas";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].srcRect.x = 2; })) << "cropped";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].dst.width = 15; })) << "scaled";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].dst.rotationDeg = 90; })) << "rotated";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].dst.mirror = true; })) << "mirrored";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].opacity = 0.5; })) << "translucent";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].colour.identity = false; })) << "colour stage";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].mask.shape = MaskShape::Rounded; })) << "masked";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].border.width = 2; })) << "bordered";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].source.kind = DrawKind::Image; })) << "an image";
  EXPECT_FALSE(with([](Scene& c) { c.draws[0].source.sourceIndex = 1; })) << "another source";
  EXPECT_FALSE(with([](Scene& c) { c.canvas.background.kind = BackgroundKind::Blur; }))
      << "blurred background";
  EXPECT_FALSE(with([](Scene& c) { c.blank = true; })) << "a blank";
}

TEST(ComposeRenderer, DirectToViewIsOneExternalPassOntoTheView) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  ExternalImageDesc ed;
  ed.width = 16;
  ed.height = 8;
  FrameBinding f;
  f.planes[0] = dev.ImportExternal(ed).value;
  f.planeCount = 1;
  f.external = true;
  f.externalMode = ExternalMode::DriverAsIs;
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.draws.push_back(VideoDraw(16, 8));
  auto view = r.CreateTarget(40, 20, TextureFormat::Rgba8);
  ASSERT_TRUE(view.ok());
  dev.log.clear();
  ASSERT_TRUE(r.DirectToView(s, f, view.value).ok)
      << (dev.errors.empty() ? "" : dev.errors.back());
  EXPECT_EQ(Count(dev.log, "pass "), 1) << "one pass, straight onto the view";
  EXPECT_EQ(Count(dev.log, "draw "), 1);
  EXPECT_EQ(r.pooledIntermediates(), 0u) << "no intermediate, no canvas";

  // Not an identity scene, or a frame for the plane upload: refused (the caller draws the canvas).
  Scene framed = s;
  framed.canvas.width = 32;
  EXPECT_FALSE(r.DirectToView(framed, f, view.value).ok);
  FrameBinding upload = f;
  upload.externalMode = ExternalMode::Upload;
  EXPECT_FALSE(r.DirectToView(s, upload, view.value).ok);
  FrameBinding planes;
  EXPECT_FALSE(r.DirectToView(s, planes, view.value).ok);
}

TEST(ComposeRenderer, DirectToViewTakesTheYAndCbCrPlanesOfAPixelBuffer) {
  FakeGpuDevice dev;
  Renderer r(&dev);
  FrameBinding f;
  f.planes[0] = Tex(dev, TextureFormat::R8, 16, 8);
  f.planes[1] = Tex(dev, TextureFormat::Rg8, 8, 4);
  f.planeCount = 2;
  Scene s;
  s.canvas.width = 16;
  s.canvas.height = 8;
  s.draws.push_back(VideoDraw(16, 8));
  auto view = r.CreateTarget(40, 20, TextureFormat::Rgba16F);
  ASSERT_TRUE(view.ok());
  dev.log.clear();
  ASSERT_TRUE(r.DirectToView(s, f, view.value).ok)
      << (dev.errors.empty() ? "" : dev.errors.back());
  EXPECT_EQ(Count(dev.log, "pass "), 1) << "the input pass, straight onto the view";
  EXPECT_EQ(Count(dev.log, "draw "), 1);
  EXPECT_EQ(r.pooledIntermediates(), 0u) << "no intermediate, no canvas";

  FrameBinding onePlane = f;
  onePlane.planeCount = 1;
  EXPECT_FALSE(r.DirectToView(s, onePlane, view.value).ok) << "a Y plane without CbCr";
}
