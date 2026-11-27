// A decoder's flush (a seek) drops the frames of the old position: after it,
// Receive hands out only frames of packets submitted after the flush. FFmpeg's
// decoder always did; VideoToolbox's waited for the frames in flight and kept
// them. Frame access and export (DecodeSession) flush on every seek and map each
// decoded frame to the timeline by its own pts, so a kept frame still lands under
// its own frame; the reads after a seek are checked here all the same.
//
// VideoToolbox on the macOS host: the software decoder (the simulator's, which
// has no hardware decoder) and the hardware one when the host has it.
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "VideoToolboxDecoder.h"
#include "core/DecodedFrameCache.h"
#include "core/MemoryBudget.h"
#include "decode/DecodeSession.h"
#include "decode/FfmpegVideoDecoder.h"

using namespace sherpa_onnx::video;

namespace {

// Both clips: frame N has flat luma 16 + (N*7)%220 at 30 fps, B-frames.
constexpr const char* kClip = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";
constexpr const char* kMkv10s = "test/fixtures/videobuffer/mkv_h264_bf_10s.mkv";

int64_t FramePts(int n) { return (n * 1000000LL + 15) / 30; }  // rounded, as the demuxer
int FrameOf(int64_t ptsUs) { return static_cast<int>((ptsUs * 30 + 500000) / 1000000); }
double ExpectedLuma(int frame) { return 16 + (frame * 7) % 220; }
double CenterLuma(const VideoFrameView& v) {
  return v.plane[0][static_cast<size_t>(v.height / 2) * v.stride[0] + v.width / 2];
}

struct NamedDecoder {
  std::string name;
  std::shared_ptr<DecoderBackend> decoder;
};

/** FFmpeg, VideoToolbox software and (where the host has it) hardware, configured. */
std::vector<NamedDecoder> Decoders(const VideoTrackInfo& track) {
  std::vector<NamedDecoder> all = {
      {"ffmpeg", std::make_shared<FfmpegVideoDecoder>()},
      {"videotoolbox software",
       std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Software)},
      {"videotoolbox hardware",
       std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Hardware)},
  };
  std::vector<NamedDecoder> ok;
  for (auto& d : all) {
    if (d.decoder->Configure(track).ok) {
      ok.push_back(std::move(d));
    } else {
      EXPECT_NE(d.name, "videotoolbox software") << "the host has VideoToolbox software";
    }
  }
  return ok;
}

FrameRequest Exact(int frame, bool retain) {
  FrameRequest r;
  r.ptsUs = FramePts(frame) + 1000;
  r.mode = SeekMode::Accurate;
  r.format = VideoPixelFormat::Nv12;
  r.retainInCache = retain;
  return r;
}

class VtFlush : public ::testing::Test {
 protected:
  void SetUp() override {
    VideoRegistry::Instance().SetCacheDir("/tmp");
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
  }
  void TearDown() override {
    for (const auto& id : ids_) VideoRegistry::Instance().Release(id);
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
  }
  std::shared_ptr<VideoEntry> Offline(const char* path) {
    auto r = VideoRegistry::Instance().CreateOfflineFromFile(path);
    EXPECT_TRUE(r.ok()) << r.status.errorMessage;
    if (!r.ok()) return nullptr;
    ids_.push_back(r.value->id());
    return r.value;
  }
  std::vector<std::string> ids_;
};

}  // namespace

// Packets of the first GOP go in and are not read out; a flush; then packets from
// the keyframe of frame 90. Nothing of the first GOP comes out after the flush, and
// every frame of the new position does.
TEST_F(VtFlush, AFlushDropsTheFramesOfTheOldPosition) {
  auto entry = Offline(kClip);
  ASSERT_TRUE(entry);
  PacketSource* src = entry->packets();
  const VideoTrackInfo& track = src->track();
  Timeline::Located at;
  ASSERT_TRUE(entry->timeline()->Locate(FramePts(90), Timeline::Pick::KeyframeAtOrBefore, &at));
  ASSERT_EQ(at.keyPtsUs, FramePts(90));
  constexpr int kOld = 12;
  constexpr int kNew = 12;
  const auto decoders = Decoders(track);
  ASSERT_GE(decoders.size(), 2u);
  for (const auto& d : decoders) {
    for (int64_t i = 0; i < kOld; ++i) {
      EncodedPacket pkt;
      ASSERT_TRUE(src->ReadPacket(i, &pkt).ok);
      ASSERT_TRUE(d.decoder->Submit(pkt).ok) << d.name;
    }
    ASSERT_TRUE(d.decoder->Flush().ok) << d.name;
    DecodedRawFrame f;
    EXPECT_FALSE(d.decoder->Receive(&f))
        << d.name << " handed out frame " << FrameOf(f.ptsUs) << " of the old position after the flush";
    for (int64_t i = at.keyDecodeIndex; i < at.keyDecodeIndex + kNew; ++i) {
      EncodedPacket pkt;
      ASSERT_TRUE(src->ReadPacket(i, &pkt).ok);
      ASSERT_TRUE(d.decoder->Submit(pkt).ok) << d.name;
    }
    ASSERT_TRUE(d.decoder->SignalEnd().ok) << d.name;
    std::vector<int> frames;
    DecodedRawFrame g;
    while (d.decoder->ReceiveWait(&g, 0)) {
      frames.push_back(FrameOf(g.ptsUs));
      g = DecodedRawFrame();
    }
    EXPECT_EQ(frames.size(), static_cast<size_t>(kNew)) << d.name;
    for (const int n : frames) {
      EXPECT_GE(n, 90) << d.name << " frame " << n << " after the flush to frame 90";
    }
    d.decoder->Close();
  }
}

// Frame access, then an export-like pass (read once, forward) after a seek back, on
// a decoder that still had frames in flight at the seek (the lookahead of the reads
// before): every frame is itself (pts and picture), and the forward pass seeks once.
TEST_F(VtFlush, FrameReadsAfterASeekBackAreTheFramesAskedFor) {
  auto entry = Offline(kClip);
  ASSERT_TRUE(entry);
  const VideoTrackInfo& track = entry->packets()->track();
  for (auto& d : Decoders(track)) {
    auto cache = std::make_shared<DecodedFrameCache>();
    DecodeSession s(entry->id(), entry->packets(), entry->timeline(), cache, d.decoder);
    s.SetTrack(track);
    s.MarkConfigured();
    auto expectFrame = [&](int frame, bool retain) {
      auto lease = s.SeekAndAcquire(Exact(frame, retain));
      ASSERT_TRUE(lease.ok()) << d.name << " frame " << frame << " " << lease.status.errorMessage;
      EXPECT_EQ(lease.value.view().ptsUs, FramePts(frame)) << d.name;
      EXPECT_NEAR(CenterLuma(lease.value.view()), ExpectedLuma(frame), 4.0)
          << d.name << " frame " << frame;
    };
    for (int f = 100; f <= 110; ++f) expectFrame(f, true);
    const int flushesBefore = s.flushCount();
    for (int f = 10; f <= 45; ++f) expectFrame(f, false);
    EXPECT_EQ(s.flushCount() - flushesBefore, 1) << d.name << " one seek back, then forward";
    for (int f = 100; f <= 115; ++f) expectFrame(f, false);
    d.decoder->Close();
  }
}
