#include "OfflineVideoEntry.h"
#include "VideoFrameAccess.h"
#include "VideoImageBridge.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "core/ColorConvert.h"
#include "core/MemoryBudget.h"
#include "decode/DecodeSession.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "decode/FakeDecoder.h"
#include "decode/FfmpegVideoDecoder.h"
#include "image/ImageRegistry.h"
#include "synth.h"

#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

// RGB of a frame must come from the range of the buffer the decoder hands out.
// Flat patches of known luma (neutral chroma) make the expected RGB exact:
// full range maps Y straight to grey, limited range maps 16..235 to 0..255.

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) {
  std::ifstream in(p);
  return in.good();
}

constexpr int kPatchW = 32;
constexpr int kTol = 3;

class ColorRangeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
  }
};

/** Same decoder, but its output is video range whatever the stream says (the
 *  way VideoToolbox is configured). */
class VideoRangeFake : public FakeDecoderBackend {
 public:
  ColorRange OutputRange(const VideoTrackInfo&) const override {
    return ColorRange::Limited;
  }
};

}  // namespace

#ifdef HAVE_FFMPEG

namespace {

struct Patch {
  int x;
  int expectRgb;
};

void ExpectPatches(const uint8_t* rgb, int stride, int height,
                   const Patch (&patches)[4], const char* what) {
  for (const auto& p : patches) {
    const uint8_t* px =
        rgb + static_cast<size_t>(height / 2) * stride + (p.x + kPatchW / 2) * 3;
    EXPECT_NEAR(px[0], p.expectRgb, kTol) << what << " R at x=" << p.x;
    EXPECT_NEAR(px[1], p.expectRgb, kTol) << what << " G at x=" << p.x;
    EXPECT_NEAR(px[2], p.expectRgb, kTol) << what << " B at x=" << p.x;
  }
}

// range_full.mp4: Y = 0 / 32 / 224 / 255, yuvj420p, tagged full range. Limited
// range math would give 0 / 19 / 242 / 255: the inner patches show it.
const Patch kFullPatches[4] = {
    {0, 0}, {kPatchW, 32}, {2 * kPatchW, 224}, {3 * kPatchW, 255}};
// range_limited.mp4: Y = 16 / 32 / 224 / 235, yuv420p, tagged limited range.
const Patch kLimitedPatches[4] = {
    {0, 0}, {kPatchW, 19}, {2 * kPatchW, 242}, {3 * kPatchW, 255}};

/** exportVideoFrame: one RGB frame through VideoFrameAccess::Acquire. */
void CheckFrameRgb(const char* fixture, const Patch (&patches)[4]) {
  const std::string path = Fixture(fixture);
  if (!Exists(path)) {
    GTEST_SKIP() << "missing " << fixture;
  }
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder());
  });
  auto r = VideoRegistry::Instance().CreateOfflineFromFile(path);
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  FrameRequest req;
  req.ptsUs = 0;
  req.mode = SeekMode::Accurate;
  req.format = VideoPixelFormat::Rgb24;
  req.packed = true;
  auto lease = VideoFrameAccess::Acquire(r.value->id(), req);
  ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
  const VideoFrameView& v = lease.value.view();
  ASSERT_EQ(v.format, VideoPixelFormat::Rgb24);
  ExpectPatches(v.plane[0], v.stride[0], v.height, patches, "exportVideoFrame");
  lease.value = VideoFrameLease();
  VideoRegistry::Instance().Release(r.value->id());
}

/** createOfflineImageBufferFromVideo: the ML input path. */
void CheckImageBufferRgb(const char* fixture, const Patch (&patches)[4]) {
  const std::string path = Fixture(fixture);
  if (!Exists(path)) {
    GTEST_SKIP() << "missing " << fixture;
  }
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder());
  });
  auto r = VideoRegistry::Instance().CreateOfflineFromFile(path);
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  ImageBridgeRequest req;
  req.sampling = SamplingMode::Times;
  req.timesUs = {0};
  auto res = VideoImageBridge::CreateImageBuffer(r.value->id(), req);
  ASSERT_TRUE(res.status.ok) << res.status.errorMessage;
  ASSERT_EQ(res.frameCount, 1);
  int w = 0;
  int h = 0;
  const uint8_t* rgb = sherpa_onnx::image::ImageRegistry::Instance()
                           .GetFrameRgbPtr(res.imageBufferId, 0, &w, &h);
  ASSERT_NE(rgb, nullptr);
  ExpectPatches(rgb, w * 3, h, patches, "image buffer");
  sherpa_onnx::image::ImageRegistry::Instance().Release(res.imageBufferId);
  VideoRegistry::Instance().Release(r.value->id());
}

}  // namespace

TEST_F(ColorRangeTest, FullRangeSourceFrameRgbKeepsBlackAndWhite) {
  CheckFrameRgb("range_full.mp4", kFullPatches);
}

TEST_F(ColorRangeTest, LimitedRangeSourceFrameRgbMapsSixteenToBlack) {
  CheckFrameRgb("range_limited.mp4", kLimitedPatches);
}

TEST_F(ColorRangeTest, FullRangeSourceImageBufferKeepsBlackAndWhite) {
  CheckImageBufferRgb("range_full.mp4", kFullPatches);
}

TEST_F(ColorRangeTest, LimitedRangeSourceImageBufferMapsSixteenToBlack) {
  CheckImageBufferRgb("range_limited.mp4", kLimitedPatches);
}

#endif  // HAVE_FFMPEG

// A decoder that rescales to video range (VideoToolbox) hands out limited
// buffers even for a full-range stream: the converter reads the buffer's range,
// not the stream's. Frame 0 of the fake decoder has Y = 16 and neutral chroma.
TEST_F(ColorRangeTest, ConverterUsesTheDecodersOutputRangeNotTheStreamsRange) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 3, 3, false);
  VideoTrackInfo t = test::DefaultTrack();
  t.range = ColorRange::Full;  // what the stream says
  src->SetTrack(t);
  auto cache = std::make_shared<DecodedFrameCache>();
  auto dec = std::make_shared<VideoRangeFake>();
  DecodeSession session("vid_off_range", src.get(), &src->timeline(), cache,
                        dec);
  FrameRequest req;
  req.ptsUs = 0;
  req.format = VideoPixelFormat::Rgb24;
  req.packed = true;
  auto lease = session.SeekAndAcquire(req);
  ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
  EXPECT_NEAR(lease.value.view().plane[0][0], 0, 1)
      << "Y=16 in a video-range buffer is black, not 16";

  // The same stream decoded by a pass-through decoder is read as full range.
  auto passthrough = std::make_shared<FakeDecoderBackend>();
  auto cache2 = std::make_shared<DecodedFrameCache>();
  DecodeSession session2("vid_off_range2", src.get(), &src->timeline(), cache2,
                         passthrough);
  auto lease2 = session2.SeekAndAcquire(req);
  ASSERT_TRUE(lease2.ok()) << lease2.status.errorMessage;
  EXPECT_NEAR(lease2.value.view().plane[0][0], 16, 1);
}

// The matrix is the one the caller passes (the stream's), not a guess from the
// height of the scaled frame: a BT.709 source scaled below 720 lines stays
// BT.709.
TEST_F(ColorRangeTest, ConvertUsesTheGivenMatrixAfterScaling) {
  // NV12 64x64 saturated red-ish chroma, Y=81 U=90 V=240.
  const int w = 64;
  const int h = 64;
  std::vector<uint8_t> y(static_cast<size_t>(w) * h, 81);
  std::vector<uint8_t> uv(static_cast<size_t>(w) * h / 2);
  for (size_t i = 0; i < uv.size(); i += 2) {
    uv[i] = 90;
    uv[i + 1] = 240;
  }
  Nv12View v;
  v.y = {y.data(), w};
  v.uv = {uv.data(), w};
  v.width = w;
  v.height = h;
  const YuvEncoding bt709{ColorMatrix::Bt709, ColorRange::Limited};
  VideoTransform id;
  AlignedBuffer full, scaled;
  VideoFrameView outFull, outScaled;
  ASSERT_TRUE(ColorConvert::Convert(v, bt709, VideoPixelFormat::Rgb24, id, 0,
                                    true, &full, &outFull)
                  .ok);
  ASSERT_TRUE(ColorConvert::Convert(v, bt709, VideoPixelFormat::Rgb24, id, 16,
                                    true, &scaled, &outScaled)
                  .ok);
  // Bt709 limited golden for YUV(81,90,240): 255, 24, 0 (601 would be 254, 0, 0).
  EXPECT_NEAR(outFull.plane[0][1], 24, 2);
  EXPECT_NEAR(outScaled.plane[0][1], 24, 2);
}

// ---------------------------------------------------------------------------
// A frame is read with the encoding of the decoder that produced it.
// ---------------------------------------------------------------------------

namespace {

/** Video-range hardware fake that stops decoding after `limit` packets, like
 *  a MediaCodec that gives up midstream. */
class DiesAfterLimitedFake : public VideoRangeFake {
 public:
  explicit DiesAfterLimitedFake(int limit) : limit_(limit) {}
  Status Submit(const EncodedPacket& p) override {
    if (++submits_ > limit_) {
      return Status::Fail(kErrDecodeFailed, "decoder gave up");
    }
    return FakeDecoderBackend::Submit(p);
  }

 private:
  int limit_;
  int submits_ = 0;
};

/** Grey level an RGB conversion gives a flat Y with neutral chroma. */
int ExpectedGrey(int y, ColorRange range) {
  if (range == ColorRange::Full) {
    return y;
  }
  const int g = static_cast<int>((y - 16) * 255.0 / 219.0 + 0.5);
  return g < 0 ? 0 : (g > 255 ? 255 : g);
}

}  // namespace

// The frame cache is shared by the decoders of one buffer. The hardware
// decoder (video range) caches frames 0..5, gives up, the entry falls back to
// a pass-through decoder (the stream's full range) and decodes frame 6 on.
// Asking for RGB afterwards must read each cached frame with the range of the
// decoder that produced it: converting the early ones with the current
// decoder's range would stretch their blacks and whites.
TEST_F(ColorRangeTest, CachedFramesKeepTheRangeOfTheDecoderThatProducedThem) {
  using sherpa_onnx::codec::CodecCatalog;
  CodecCatalog::Instance().Clear();
  RegisterFakeDecoderProvidersForTest();
  RegisterNamedVideoCodec("mc.sw", "h264", false, false, 0, 0, 4096, 4096, 2, 2,
                          0, 16, 16, 4, 0);
  SetNamedDecoderOpener([](const std::string& name)
                            -> std::unique_ptr<DecoderBackend> {
    if (name == "mc.sw") {
      return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend());
    }
    return nullptr;
  });
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new DiesAfterLimitedFake(6));
  });
  sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
  sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();

  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), 12, 3, false);
  VideoTrackInfo t = test::DefaultTrack();
  t.range = ColorRange::Full;  // what the stream says, and the software fake
  src->SetTrack(t);
  auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_NE(e, nullptr);

  auto timeOf = [&](int64_t pres) {
    SampleEntry s;
    EXPECT_TRUE(e->timeline()->Get(pres, &s).ok);
    return s.ptsUs;
  };

  // 1. Frames 0..5 as stored NV12 (hardware, video range), kept in the cache.
  for (int i = 0; i < 6; ++i) {
    FrameRequest req;
    req.ptsUs = timeOf(i);
    req.applyTransform = false;
    auto lease = VideoFrameAccess::Acquire(e->id(), req);
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().encoding.range, ColorRange::Limited) << i;
  }
  // 2. Frame 8: the hardware decoder gives up, software takes over.
  {
    FrameRequest req;
    req.ptsUs = timeOf(8);
    req.applyTransform = false;
    auto lease = VideoFrameAccess::Acquire(e->id(), req);
    ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().encoding.range, ColorRange::Full);
  }
  EXPECT_EQ(e->lastDecoderDecision().tier, sherpa_onnx::codec::Tier::Software)
      << "the entry fell back";

  // 3. RGB of every frame decoded so far, from the cache or fresh.
  for (int i = 0; i <= 8; ++i) {
    FrameRequest req;
    req.ptsUs = timeOf(i);
    req.format = VideoPixelFormat::Rgb24;
    req.packed = true;
    auto lease = VideoFrameAccess::Acquire(e->id(), req);
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
    const ColorRange producer = i < 6 ? ColorRange::Limited : ColorRange::Full;
    const int expect = ExpectedGrey(FakeDecoderBackend::IdentityLuma(i), producer);
    const VideoFrameView& v = lease.value.view();
    const uint8_t* px = v.plane[0] + (v.height / 2) * v.stride[0] + (v.width / 2) * 3;
    EXPECT_NEAR(px[0], expect, 3) << "frame " << i << " R";
    EXPECT_NEAR(px[1], expect, 3) << "frame " << i << " G";
    EXPECT_NEAR(px[2], expect, 3) << "frame " << i << " B";
  }
  VideoRegistry::Instance().Release(e->id());
  SetNamedDecoderOpener({});
  CodecCatalog::Instance().Clear();
}
