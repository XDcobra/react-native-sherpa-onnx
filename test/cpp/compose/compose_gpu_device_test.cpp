// Canvas and plane format selection from probed capabilities, and the frame
// lifetime contract (decoder leases held until the fence of the submission
// that samples them), against a recording fake GpuDevice.

#include "compose/CanvasFormat.h"
#include "compose/FrameLifetime.h"
#include "fake_gpu_device.h"

#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using sherpa_onnx::video::compose::test::FakeGpuDevice;

namespace {

GpuCaps Gles(int version, bool halfFloat = false, bool fullFloat = false,
             bool norm16 = false) {
  GpuCaps c;
  c.backend = Backend::Gles3;
  c.glesVersion = version;
  c.colorBufferHalfFloat = halfFloat;
  c.colorBufferFloat = fullFloat;
  c.textureNorm16 = norm16;
  return c;
}

GpuCaps Metal() {
  GpuCaps c;
  c.backend = Backend::Metal;
  return c;
}

}  // namespace

TEST(ComposeCanvasFormat, EightBitOutputIsRgba8Everywhere) {
  EXPECT_EQ(SelectCanvasFormat(Gles(30), 8), TextureFormat::Rgba8);
  EXPECT_EQ(SelectCanvasFormat(Gles(32, true, true), 8), TextureFormat::Rgba8);
  EXPECT_EQ(SelectCanvasFormat(Metal(), 8), TextureFormat::Rgba8);
}

TEST(ComposeCanvasFormat, TenBitOutputPrefersRenderableHalfFloat) {
  EXPECT_EQ(SelectCanvasFormat(Metal(), 10), TextureFormat::Rgba16F);
  EXPECT_EQ(SelectCanvasFormat(Gles(32), 10), TextureFormat::Rgba16F) << "ES 3.2 core";
  EXPECT_EQ(SelectCanvasFormat(Gles(30, true), 10), TextureFormat::Rgba16F);
  EXPECT_EQ(SelectCanvasFormat(Gles(30, false, true), 10), TextureFormat::Rgba16F);
  EXPECT_EQ(SelectCanvasFormat(Gles(30), 10), TextureFormat::Rgb10A2)
      << "ES 3.0 without the extensions: RGB10_A2 is always renderable";
  EXPECT_EQ(SelectCanvasFormat(Gles(31), 10), TextureFormat::Rgb10A2);
  EXPECT_TRUE(HalfFloatRenderable(Metal()));
  EXPECT_TRUE(HalfFloatRenderable(Gles(32)));
  EXPECT_FALSE(HalfFloatRenderable(Gles(30)));
}

TEST(ComposeCanvasFormat, PlaneFormatsFollowBitDepthAndNorm16) {
  TextureFormat y = TextureFormat::Rgba8;
  TextureFormat uv = TextureFormat::Rgba8;
  ASSERT_TRUE(SelectPlaneFormats(Gles(30), 8, &y, &uv).ok);
  EXPECT_EQ(y, TextureFormat::R8);
  EXPECT_EQ(uv, TextureFormat::Rg8);
  ASSERT_TRUE(SelectPlaneFormats(Metal(), 10, &y, &uv).ok);
  EXPECT_EQ(y, TextureFormat::R16);
  EXPECT_EQ(uv, TextureFormat::Rg16);
  ASSERT_TRUE(SelectPlaneFormats(Gles(30, false, false, true), 10, &y, &uv).ok);
  EXPECT_EQ(y, TextureFormat::R16);
  // No norm16 (the emulator): the same samples as integers, never a silent 8-bit.
  ASSERT_TRUE(SelectPlaneFormats(Gles(32), 10, &y, &uv).ok);
  EXPECT_EQ(y, TextureFormat::R16Uint);
  EXPECT_EQ(uv, TextureFormat::Rg16Uint);
  EXPECT_FALSE(SelectPlaneFormats(Metal(), 12, &y, &uv).ok);
}

TEST(ComposeFrameLifetime, LeasesLiveUntilTheirFenceCompletes) {
  FakeGpuDevice gpu;
  InFlightFrames inFlight;
  std::vector<std::weak_ptr<int>> watch;
  std::vector<uint32_t> textures;
  for (int i = 0; i < 3; ++i) {
    auto lease = std::make_shared<int>(i);
    watch.push_back(lease);
    ExternalImageDesc ext;
    ext.width = 16;
    ext.height = 16;
    auto tex = gpu.ImportExternal(ext);
    ASSERT_TRUE(tex.ok());
    textures.push_back(tex.value);
    auto fence = gpu.Submit();
    ASSERT_TRUE(fence.ok());
    inFlight.Hold(fence.value, std::move(lease), tex.value);
  }
  EXPECT_EQ(inFlight.held(), 3u);
  EXPECT_EQ(inFlight.Collect(gpu), 0u) << "nothing completed yet";
  for (const auto& w : watch) {
    EXPECT_FALSE(w.expired());
  }
  gpu.CompleteUpTo(2);
  EXPECT_EQ(inFlight.Collect(gpu), 2u);
  EXPECT_TRUE(watch[0].expired());
  EXPECT_TRUE(watch[1].expired());
  EXPECT_FALSE(watch[2].expired()) << "its submission is still on the GPU";
  EXPECT_EQ(gpu.released, (std::vector<uint32_t>{textures[0], textures[1]}));
  ASSERT_TRUE(inFlight.Drain(gpu, 1000).ok);
  EXPECT_TRUE(watch[2].expired());
  EXPECT_EQ(inFlight.held(), 0u);
  EXPECT_EQ(gpu.liveTextures(), 0u);
  EXPECT_TRUE(gpu.errors.empty());
}

TEST(ComposeFrameLifetime, ARenderedFrameRoundTripOnTheFake) {
  // The shape of one frame on the GPU path: import, draw into the canvas,
  // read back asynchronously, submit, release after the fence.
  FakeGpuDevice gpu(Metal());
  TextureDesc canvasDesc;
  canvasDesc.format = SelectCanvasFormat(gpu.caps(), 8);
  canvasDesc.width = 4;
  canvasDesc.height = 2;
  canvasDesc.renderable = true;
  auto canvas = gpu.CreateTexture(canvasDesc);
  ASSERT_TRUE(canvas.ok());
  auto target = gpu.CreateRenderTarget(canvas.value);
  ASSERT_TRUE(target.ok());
  PipelineDesc pd;
  pd.program = ShaderProgram::Draw;
  pd.blend = BlendMode::PremultipliedOver;
  auto pipeline = gpu.CreatePipeline(pd);
  ASSERT_TRUE(pipeline.ok());
  ExternalImageDesc ext;
  ext.width = 4;
  ext.height = 2;
  auto frame = gpu.ImportExternal(ext);
  ASSERT_TRUE(frame.ok());

  const ClearColor red{1, 0, 0, 1};
  ASSERT_TRUE(gpu.BeginPass(target.value, &red).ok);
  DrawQuadCmd cmd;
  cmd.pipeline = pipeline.value;
  cmd.textures[0] = frame.value;
  cmd.textureCount = 1;
  ASSERT_TRUE(gpu.DrawQuad(cmd).ok);
  ASSERT_TRUE(gpu.EndPass().ok);
  auto rb = gpu.RequestReadback(target.value, {0, 0, 4, 2});
  ASSERT_TRUE(rb.ok());
  auto fence = gpu.Submit();
  ASSERT_TRUE(fence.ok());
  InFlightFrames inFlight;
  auto lease = std::make_shared<int>(7);
  std::weak_ptr<int> watch = lease;
  inFlight.Hold(fence.value, std::move(lease), frame.value);

  std::vector<uint8_t> px(4 * 2 * 4, 0);
  EXPECT_EQ(gpu.ReadPixels(rb.value, px.data(), 16).errorCode, kErrTryAgain);
  gpu.CompleteUpTo(fence.value);
  ASSERT_TRUE(gpu.ReadPixels(rb.value, px.data(), 16).ok);
  EXPECT_EQ(px[0], 255);
  EXPECT_EQ(px[1], 0);
  EXPECT_EQ(px[3], 255);
  EXPECT_EQ(inFlight.Collect(gpu), 1u);
  EXPECT_TRUE(watch.expired());
  // Drawing with the released frame is an error the fake reports.
  ASSERT_TRUE(gpu.BeginPass(target.value, nullptr).ok);
  EXPECT_FALSE(gpu.DrawQuad(cmd).ok);
  ASSERT_TRUE(gpu.EndPass().ok);
}
