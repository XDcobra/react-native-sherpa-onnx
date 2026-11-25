// X-15: the compositor's failures carry codes a caller can act on, instead of
// VIDEO_BUFFER_INVALID_STATE for every condition.
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "compose/CubeLut.h"
#include "compose/EncodePipeline.h"
#include "compose/GpuExportPlatform.h"
#include "compose/ImageDecode.h"
#include "compose/LutTextures.h"
#include "compose/Renderer.h"
#include "compose/text/TextStage.h"
#include "fake_gpu_device.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using sherpa_onnx::video::compose::test::FakeGpuDevice;

namespace {

/** A platform without a text engine. */
struct NoTextPlatform : GpuExportPlatform {
  FakeGpuDevice* dev;
  explicit NoTextPlatform(FakeGpuDevice* d) : dev(d) {}
  GpuDevice* device() override { return dev; }
  std::string description() const override { return "fake"; }
  Result<GpuSourceDecoder> OpenDecoder(const std::string&, const VideoTrackInfo&) override {
    Result<GpuSourceDecoder> r;
    r.status = Status::Fail(kErrDecoderUnavailable, "no decoder");
    return r;
  }
  std::unique_ptr<text::TextRasterizer> CreateTextRasterizer() override { return nullptr; }
  Result<std::unique_ptr<OutputSink>> MakeSink(EncoderBackend*, EncoderInput, const OutputColor&,
                                               const AffineMap&, int, int) override {
    Result<std::unique_ptr<OutputSink>> r;
    r.status = Status::Fail(kErrEncoderUnavailable, "no");
    return r;
  }
};

}  // namespace

TEST(ComposeErrorCodes, NoTextEngineIsATextFailure) {
  FakeGpuDevice dev;
  NoTextPlatform platform(&dev);
  text::TextStage stage;
  CompositionInput in;
  Status st = stage.Prepare(R"([{"text":"a","fromUs":0,"toUs":9}])", &platform, &in);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, std::string("VIDEO_COMPOSE_TEXT_FAILED")) << st.errorMessage;
}

TEST(ComposeErrorCodes, NoImageDecoderIsAnUnavailableDecoder) {
  DecodedImage img;
  Status st = DecodeImageFile("/nowhere.png", 64, &img);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, std::string(kErrDecoderUnavailable)) << st.errorMessage;
}

TEST(ComposeErrorCodes, ALutWithoutAGpuIsAnUnavailableGpu) {
  LutTextures luts(nullptr);
  CubeLut cube;
  cube.size3d = 2;
  cube.data3d.assign(2 * 2 * 2 * 3, 0.5f);
  auto r = luts.Upload(cube);
  ASSERT_FALSE(r.status.ok);
  EXPECT_EQ(r.status.errorCode, std::string(kErrGpuUnavailable)) << r.status.errorMessage;
}

TEST(ComposeErrorCodes, APipelineMisuseIsInternal) {
  FakeGpuDevice dev;
  Renderer renderer(&dev);
  EncodePipeline pipe(&renderer, nullptr);
  Status st = pipe.Begin(16, 16, TextureFormat::Rgba8);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, std::string("VIDEO_COMPOSE_INTERNAL_ERROR")) << st.errorMessage;
}
