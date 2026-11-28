// G3: the GPU input path without a GPU. GpuDecodeSession over the fake
// decoder (forward reads, jumps, seeks, reorder delay, one-image sources),
// FrameUploader against the fake device (formats, pooling, lease lifetime
// through InFlightFrames) and the renderer's choice of external stage.

#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "compose/FrameLifetime.h"
#include "compose/FrameUpload.h"
#include "compose/GpuDecodeSession.h"
#include "compose/Renderer.h"
#include "decode/FakeDecoder.h"
#include "decode/MemoryPacketSource.h"
#include "fake_gpu_device.h"
#include "synth.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace {

using test::FakeGpuDevice;

/** A binder that records which frame it bound (the fake decoder's identity luma). */
struct Recorder {
  std::vector<int> lumas;
  FrameBinder binder() {
    return [this](DecodedRawFrame&& f) {
      Result<FrameBinding> r;
      lumas.push_back(f.view.y.data != nullptr ? f.view.y.data[0] : -1);
      r.value.planeCount = 2;
      r.value.lease = std::make_shared<DecodedRawFrame>(std::move(f));
      return r;
    };
  }
};

struct Fixture {
  MemoryPacketSource source;
  std::shared_ptr<FakeDecoderBackend> decoder = std::make_shared<FakeDecoderBackend>();
  Recorder rec;
  std::unique_ptr<GpuDecodeSession> session;
  explicit Fixture(int frames = 45, int gop = 15) {
    ::sherpa_onnx::video::test::FillIpp(&source, frames, gop, false);
    session = std::make_unique<GpuDecodeSession>(&source, &source.timeline(), decoder,
                                                 rec.binder());
  }
};

TEST(ComposeGpuInput, ForwardReadsDecodeOnce) {
  Fixture fx;
  for (int i = 0; i < 45; ++i) {
    auto b = fx.session->Acquire(i);
    ASSERT_TRUE(b.ok()) << i << ": " << b.status.errorMessage;
    EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(i)) << i;
  }
  EXPECT_EQ(fx.session->seeks(), 1);
  EXPECT_EQ(fx.session->dropped(), 0);
  EXPECT_EQ(fx.decoder->submitCount(), 45);
}

TEST(ComposeGpuInput, JumpInsideTheGopDecodesThrough) {
  Fixture fx;
  ASSERT_TRUE(fx.session->Acquire(0).ok());
  ASSERT_TRUE(fx.session->Acquire(7).ok());
  EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(7));
  EXPECT_EQ(fx.session->seeks(), 1);
  EXPECT_EQ(fx.session->dropped(), 6);
}

TEST(ComposeGpuInput, FarJumpAndBackwardsSeek) {
  Fixture fx;
  ASSERT_TRUE(fx.session->Acquire(0).ok());
  // Two GOPs ahead: a seek to frame 30's keyframe beats decoding 1..29.
  ASSERT_TRUE(fx.session->Acquire(31).ok());
  EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(31));
  EXPECT_EQ(fx.session->seeks(), 2);
  EXPECT_LE(fx.decoder->submitCount(), 1 + 2);
  // Backwards: seek again.
  ASSERT_TRUE(fx.session->Acquire(3).ok());
  EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(3));
  EXPECT_EQ(fx.session->seeks(), 3);
  // The same frame twice (a still) decodes it again: a bound frame is gone.
  ASSERT_TRUE(fx.session->Acquire(3).ok());
  EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(3));
  EXPECT_EQ(fx.session->seeks(), 4);
}

// A decoder that holds frames back (reorder / thread delay) and has a small
// input queue: the session feeds, waits, and signals the end for the last
// frames.
TEST(ComposeGpuInput, DelayedDecoderReachesTheLastFrame) {
  Fixture fx(20, 10);
  fx.decoder->setEmitDelay(3);
  fx.decoder->setInputLimit(4);
  for (int i : {0, 1, 2, 10, 18, 19}) {
    auto b = fx.session->Acquire(i);
    ASSERT_TRUE(b.ok()) << i << ": " << b.status.errorMessage;
    EXPECT_EQ(fx.rec.lumas.back(), FakeDecoderBackend::IdentityLuma(i)) << i;
  }
}

TEST(ComposeGpuInput, OutOfRangeFails) {
  Fixture fx(10, 10);
  EXPECT_EQ(fx.session->Acquire(10).status.errorCode, kErrFrameOutOfRange);
  EXPECT_EQ(fx.session->Acquire(-1).status.errorCode, kErrFrameOutOfRange);
}

// A one-image source (SurfaceTexture): while the previous binding's lease is
// held, the binder answers VIDEO_TRY_AGAIN and the frame stays in the session.
TEST(ComposeGpuInput, OneImageSourceWaitsForTheLease) {
  MemoryPacketSource source;
  ::sherpa_onnx::video::test::FillIpp(&source, 10, 10, false);
  auto decoder = std::make_shared<FakeDecoderBackend>();
  std::weak_ptr<void> held;
  std::vector<int> bound;
  GpuDecodeSession session(&source, &source.timeline(), decoder, [&](DecodedRawFrame&& f) {
    Result<FrameBinding> r;
    if (!held.expired()) {
      r.status = Status::Fail(kErrTryAgain, "previous image in flight");
      return r;
    }
    bound.push_back(f.view.y.data[0]);
    auto token = std::make_shared<int>(0);
    held = token;
    r.value.lease = token;
    return r;
  });
  auto first = session.Acquire(0);
  ASSERT_TRUE(first.ok());
  auto blocked = session.Acquire(1);
  EXPECT_EQ(blocked.status.errorCode, kErrTryAgain);
  const int submits = decoder->submitCount();
  first.value.lease.reset();  // the GPU finished with frame 0
  auto second = session.Acquire(1);
  ASSERT_TRUE(second.ok()) << second.status.errorMessage;
  EXPECT_EQ(bound, (std::vector<int>{FakeDecoderBackend::IdentityLuma(0),
                                     FakeDecoderBackend::IdentityLuma(1)}));
  EXPECT_EQ(session.seeks(), 1) << "the kept frame is used, nothing decoded again";
  EXPECT_EQ(decoder->submitCount(), submits);
}

DecodedRawFrame Planes(int w, int h, int bitDepth, std::vector<uint8_t>* store) {
  const int bpp = bitDepth > 8 ? 2 : 1;
  store->assign(static_cast<size_t>(w) * h * bpp + static_cast<size_t>(w) * ((h + 1) / 2) * bpp, 0);
  DecodedRawFrame f;
  f.bitDepth = bitDepth;
  f.view.width = w;
  f.view.height = h;
  f.view.y = {store->data(), w * bpp};
  f.view.uv = {store->data() + static_cast<size_t>(w) * h * bpp, ((w + 1) / 2) * 2 * bpp};
  return f;
}

TEST(ComposeGpuInput, UploaderFormatsPerCaps) {
  std::vector<uint8_t> store;
  YuvEncoding enc;
  enc.matrix = ColorMatrix::Bt709;
  {
    GpuCaps caps;
    caps.backend = Backend::Gles3;
    FakeGpuDevice dev(caps);
    FrameUploader up(&dev);
    auto b8 = up.Upload(Planes(64, 48, 8, &store), enc);
    ASSERT_TRUE(b8.ok());
    EXPECT_FALSE(b8.value.integerPlanes);
    EXPECT_EQ(b8.value.layout, PlaneLayout::Unorm8);
    // GLES without norm16 (the emulator, the MediaTek phone): integer planes.
    auto b10 = up.Upload(Planes(64, 48, 10, &store), enc);
    ASSERT_TRUE(b10.ok()) << b10.status.errorMessage;
    EXPECT_TRUE(b10.value.integerPlanes);
    EXPECT_EQ(b10.value.layout, PlaneLayout::Msb16);
    EXPECT_EQ(b10.value.bitDepth, 10);
  }
  {
    GpuCaps caps;
    caps.backend = Backend::Metal;
    FakeGpuDevice dev(caps);
    FrameUploader up(&dev);
    auto b10 = up.Upload(Planes(64, 48, 10, &store), enc);
    ASSERT_TRUE(b10.ok());
    EXPECT_FALSE(b10.value.integerPlanes);
  }
}

// Leases go to InFlightFrames with the fence; the pair returns to the pool
// only once that fence completed, and is then reused.
TEST(ComposeGpuInput, UploadLeaseLivesUntilTheFence) {
  FakeGpuDevice dev;
  std::vector<uint8_t> store;
  FrameUploader up(&dev);
  InFlightFrames inflight;
  auto b = up.Upload(Planes(64, 48, 8, &store), YuvEncoding{});
  ASSERT_TRUE(b.ok());
  const uint32_t y = b.value.planes[0];
  auto fence = dev.Submit();
  inflight.Hold(fence.value, std::move(b.value.lease));
  b.value = FrameBinding();
  EXPECT_EQ(up.inUse(), 1u);
  EXPECT_EQ(inflight.Collect(dev), 0u);
  EXPECT_EQ(up.inUse(), 1u) << "the GPU may still sample the planes";
  // A second frame meanwhile gets a pair of its own.
  auto b2 = up.Upload(Planes(64, 48, 8, &store), YuvEncoding{});
  ASSERT_TRUE(b2.ok());
  EXPECT_NE(b2.value.planes[0], y);
  b2.value.lease.reset();
  dev.CompleteUpTo(fence.value);
  EXPECT_EQ(inflight.Collect(dev), 1u);
  EXPECT_EQ(up.inUse(), 0u);
  const size_t textures = dev.liveTextures();
  auto b3 = up.Upload(Planes(64, 48, 8, &store), YuvEncoding{});
  ASSERT_TRUE(b3.ok());
  EXPECT_EQ(dev.liveTextures(), textures) << "reused from the pool";
  // A frame of another size: a new pair; free pairs beyond the pool size go.
  b3.value.lease.reset();
  for (int w : {32, 48, 80, 96, 112}) {
    auto o = up.Upload(Planes(w, 32, 8, &store), YuvEncoding{});
    ASSERT_TRUE(o.ok());
  }
  EXPECT_LE(up.pooled(), 5u);
  EXPECT_TRUE(dev.errors.empty()) << dev.errors.front();
}

TEST(ComposeGpuInput, UploaderRejectsFramesWithoutPlanes) {
  FakeGpuDevice dev;
  FrameUploader up(&dev);
  DecodedRawFrame f;
  EXPECT_FALSE(up.Upload(f, YuvEncoding{}).ok());
}

Scene ExternalScene() {
  Scene s;
  s.canvas.width = 32;
  s.canvas.height = 16;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = 0;
  d.source.width = 32;
  d.source.height = 16;
  d.srcRect = {0, 0, 32, 16};
  d.dst = {16, 8, 32, 16, 0, false};
  s.draws.push_back(d);
  return s;
}

/** Renders one external frame planned `mode` on the fake device. */
Status RenderExternal(ExternalMode mode) {
  GpuCaps caps;
  caps.backend = Backend::Gles3;
  caps.yuvTarget = true;
  FakeGpuDevice dev(caps);
  Renderer renderer(&dev);
  ExternalImageDesc d;
  d.width = 32;
  d.height = 16;
  auto tex = dev.ImportExternal(d);
  FrameBinding f;
  f.external = true;
  f.planes[0] = tex.value;
  f.planeCount = 1;
  f.externalMode = mode;
  auto canvas = renderer.CreateTarget(32, 16, TextureFormat::Rgba8);
  const Status st = renderer.Render(ExternalScene(), [&](const Draw&) { return &f; }, canvas.value);
  renderer.ReleaseTarget(&canvas.value);
  return st;
}

TEST(ComposeGpuInput, ExternalStagePerPlan) {
  for (auto mode : {ExternalMode::DriverAsIs, ExternalMode::DriverUndo, ExternalMode::YuvTarget}) {
    GpuCaps caps;
    caps.backend = Backend::Gles3;
    caps.yuvTarget = true;
    FakeGpuDevice dev(caps);
    Renderer renderer(&dev);
    ExternalImageDesc d;
    d.width = 32;
    d.height = 16;
    auto tex = dev.ImportExternal(d);
    FrameBinding f;
    f.external = true;
    f.planes[0] = tex.value;
    f.planeCount = 1;
    f.externalMode = mode;
    auto canvas = renderer.CreateTarget(32, 16, TextureFormat::Rgba8);
    ASSERT_TRUE(canvas.ok());
    ASSERT_TRUE(renderer.Render(ExternalScene(), [&](const Draw&) { return &f; }, canvas.value).ok);
    // The first draw of the log is the input pass.
    uint32_t pipeline = 0;
    for (const auto& line : dev.log) {
      if (line.rfind("draw ", 0) == 0) {
        pipeline = static_cast<uint32_t>(std::stoul(line.substr(5)));
        break;
      }
    }
    ASSERT_NE(pipeline, 0u);
    EXPECT_EQ(dev.programOf(pipeline), mode == ExternalMode::YuvTarget
                                           ? ShaderProgram::ExternalYuvToRgb
                                           : ShaderProgram::ExternalToRgb)
        << ExternalModeName(mode);
    renderer.ReleaseTarget(&canvas.value);
  }
  // An external frame planned for upload never renders.
  EXPECT_EQ(RenderExternal(ExternalMode::Upload).errorCode, kErrInvalidArgument);
}

}  // namespace
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
