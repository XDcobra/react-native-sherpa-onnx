// SceneBuilder against the real export, frame for frame: today's CPU export
// (FakeDecoder identity frames, a capturing encoder) and the compositor's
// output timeline must agree on the frame count, every output pts, which
// source frame (or blank) each frame shows, which overlays are visible, and
// the output size. The plan-timing rules exist twice until G5 moves the
// export onto the compositor; this test keeps both copies equal.

#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "compose/SceneBuilder.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"
#include "synth.h"

#include "image/decode/vendor/stb_image_write.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

#ifdef HAVE_FFMPEG
namespace {

constexpr int64_t kF = 33333;
constexpr uint8_t kOverlayLuma = 235;  // white PNG on BT.709 limited

struct Frames {
  std::vector<int64_t> pts;
  std::vector<int> probeY;
  std::vector<std::pair<int, int>> sizes;
};

/** Records pts, size and the luma at the frame centre of every encoded frame. */
class Capture : public FakeEncoder {
 public:
  explicit Capture(Frames* out) : out_(out) {}
  Status Encode(const RawFrame& f, std::vector<EncodedPacket>* out) override {
    out_->pts.push_back(f.ptsUs);
    const int x = f.nv12.width / 2;
    const int y = f.nv12.height / 2;
    out_->probeY.push_back(f.nv12.y.data[static_cast<size_t>(y) * f.nv12.y.stride + x]);
    out_->sizes.emplace_back(f.nv12.width, f.nv12.height);
    return FakeEncoder::Encode(f, out);
  }

 private:
  Frames* out_;
};

std::string WhitePng(const std::string& name) {
  std::vector<uint8_t> px(8 * 8 * 4, 255);
  const std::string path = std::string(::testing::TempDir()) + name;
  FILE* f = fopen(path.c_str(), "wb");
  EXPECT_NE(f, nullptr);
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) {
        fwrite(data, 1, static_cast<size_t>(size), static_cast<FILE*>(ctx));
      },
      f, 8, 8, 4, px.data(), 32);
  fclose(f);
  return path;
}

class ComposeExportParity : public ::testing::Test {
 protected:
  void SetUp() override {
    RegisterDecoderFactory(
        []() { return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend()); });
    RegisterEncoderFactory(
        [this]() { return std::unique_ptr<EncoderBackend>(new Capture(&frames_)); });
    RegisterFakeDecoderProvidersForTest();
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  std::shared_ptr<OfflineVideoEntry> Clip(int frames, int rotation = 0) {
    auto src = std::make_unique<MemoryPacketSource>();
    sherpa_onnx::video::test::FillIpp(src.get(), frames, 3, false);
    if (rotation != 0) {
      VideoTrackInfo t = sherpa_onnx::video::test::DefaultTrack();
      t.transform.rotationDegrees = rotation;
      if (rotation == 90 || rotation == 270) {
        std::swap(t.displayWidth, t.displayHeight);
      }
      src->SetTrack(t);
    }
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }

  /**
   * Exports `ranges` (+ overlays) through VideoExportSession and builds the
   * same composition, then compares frame by frame.
   */
  void ExpectParity(const std::shared_ptr<OfflineVideoEntry>& e,
                    std::vector<ExportRange> ranges,
                    std::vector<ExportOverlaySpec> overlays = {}, int maxSide = 0) {
    frames_ = Frames{};
    VideoExportOptions opts;
    opts.audioSource = ExportAudioSource::None;
    opts.segments = ranges;
    opts.overlays = overlays;
    opts.maxSide = maxSide;
    const std::string path = std::string(::testing::TempDir()) + "compose_parity.mkv";
    auto st = VideoExportSession::Run(e->id(), path, "mkv", opts, nullptr, nullptr);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    unlink(path.c_str());

    const VideoTrackInfo& track = e->packets()->track();
    CompositionInput in;
    in.main.timeline = e->timeline();
    in.main.width = track.codedWidth;
    in.main.height = track.codedHeight;
    in.main.displayWidth = track.displayWidth;
    in.main.displayHeight = track.displayHeight;
    in.main.transform = track.transform;
    in.main.nominalFps = track.nominalFps;
    in.main.color = SourceColorForTrack(track, track.range);
    in.output = OutputColorForExport(track, track.range, true);
    in.maxSide = maxSide;
    ASSERT_TRUE(BuildExportPlan(ranges, e->timeline()->startUs(), e->timeline()->endUs(),
                                &in.plan)
                    .ok);
    for (size_t i = 0; i < overlays.size(); ++i) {
      OverlayInput o;
      o.spec = overlays[i];
      o.image.kind = DrawKind::Image;
      o.image.width = 8;
      o.image.height = 8;
      o.image.texture = static_cast<uint32_t>(100 + i);
      o.image.alpha = AlphaMode::Premultiplied;
      o.image.color = ImageSourceColor();
      in.overlays.push_back(o);
    }
    auto c = Composition::Prepare(std::move(in));
    ASSERT_TRUE(c.ok()) << c.status.errorMessage;
    const Composition& comp = c.value;

    ASSERT_EQ(comp.frameCount(), static_cast<int64_t>(frames_.pts.size()));
    for (int64_t k = 0; k < comp.frameCount(); ++k) {
      OutputFrame f;
      ASSERT_TRUE(comp.FrameAt(k, &f).ok);
      EXPECT_EQ(f.outPtsUs, frames_.pts[k]) << "pts of output frame " << k;
      auto scene = comp.SceneFor(f);
      ASSERT_TRUE(scene.ok());
      bool overlayAtCentre = false;
      for (const Draw& d : scene.value.draws) {
        if (d.source.kind == DrawKind::Image) {
          const double h = ResolvedHeight(d.dst, d.srcRect);
          overlayAtCentre |= std::abs(d.dst.cx - comp.width() / 2.0) < d.dst.width / 2 &&
                             std::abs(d.dst.cy - comp.height() / 2.0) < h / 2;
        }
      }
      const int want = overlayAtCentre ? kOverlayLuma
                       : f.blank       ? 16
                                       : FakeDecoderBackend::IdentityLuma(f.sourceFrame);
      EXPECT_EQ(frames_.probeY[k], want)
          << "output frame " << k << (f.blank ? " (blank)" : "") << " source "
          << f.sourceFrame;
      EXPECT_EQ(frames_.sizes[k], std::make_pair(comp.width(), comp.height())) << k;
    }
  }

  Frames frames_;
};

}  // namespace

TEST_F(ComposeExportParity, SegmentsInAnyOrderAndRepeated) {
  auto e = Clip(30);
  ExpectParity(e, {{20 * kF, 25 * kF}, {0, 5 * kF}, {3 * kF, 6 * kF}});
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ComposeExportParity, SeamsInsideFramesAndAShortPiece) {
  auto e = Clip(30);
  ExpectParity(e, {{static_cast<int64_t>(2.4 * kF), static_cast<int64_t>(5.6 * kF)},
                   {static_cast<int64_t>(7.6 * kF), static_cast<int64_t>(7.9 * kF)},
                   {static_cast<int64_t>(10.3 * kF), static_cast<int64_t>(12.2 * kF)},
                   {static_cast<int64_t>(28.5 * kF), 40 * kF}});
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ComposeExportParity, BlanksAnywhere) {
  auto e = Clip(30);
  ExpectParity(e, {ExportRange::Blank(4 * kF), {10 * kF, 15 * kF}, ExportRange::Blank(3 * kF),
                   {20 * kF, 23 * kF}, ExportRange::Blank(50000), ExportRange::Blank(10)});
  ExpectParity(e, {ExportRange::Blank(7 * kF)});
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ComposeExportParity, OverlayWindowsAcrossSeamsAndBlanks) {
  auto e = Clip(30);
  ExportOverlaySpec a;
  a.imagePath = WhitePng("parity_a.png");
  a.fromUs = 5 * kF;
  a.toUs = static_cast<int64_t>(7.5 * kF);
  a.x = 0.25;
  a.y = 0.25;
  a.w = 0.5;
  a.h = 0.5;
  ExportOverlaySpec b = a;
  b.fromUs = static_cast<int64_t>(9.5 * kF);
  b.toUs = 12 * kF;
  ExpectParity(e, {{20 * kF, 25 * kF}, ExportRange::Blank(3 * kF), {0, 5 * kF}}, {a, b});
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ComposeExportParity, RotationAndMaxSide) {
  for (int rot : {90, 180, 270}) {
    auto e = Clip(10, rot);
    ExpectParity(e, {{2 * kF, 6 * kF}});
    ExpectParity(e, {{0, 3 * kF}, ExportRange::Blank(kF)}, {}, 40);
    VideoRegistry::Instance().Release(e->id());
  }
  auto e = Clip(10);
  ExpectParity(e, {{0, 10 * kF}}, {}, 50);
  VideoRegistry::Instance().Release(e->id());
}
#endif  // HAVE_FFMPEG
