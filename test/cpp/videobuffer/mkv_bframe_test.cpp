#include "OfflineVideoEntry.h"
#include "VideoFrameAccess.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

// Matroska / WebM sources with B-frames: the container stores no dts, so the
// demuxer sees packets in decode order with a pts only (the first packets of a
// reordered stream have no dts at all). Frame N of each fixture has flat luma
// 16 + (N*7)%220 at 30 fps, so a frame's identity is its luma.

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

double ExpectedLuma(int frame) { return 16 + (frame * 7) % 220; }

/** Mean luma of every exported frame, in the order the encoder receives them. */
class LumaEncoder : public FakeEncoder {
 public:
  explicit LumaEncoder(std::vector<double>* out) : out_(out) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* packets) override {
    const auto& nv = frame.nv12;
    double sum = 0;
    int n = 0;
    for (int y = nv.height / 8; y < nv.height; y += nv.height / 4) {
      for (int x = nv.width / 8; x < nv.width; x += nv.width / 4) {
        sum += nv.y.data[static_cast<size_t>(y) * nv.y.stride + x];
        ++n;
      }
    }
    out_->push_back(n > 0 ? sum / n : -1);
    return FakeEncoder::Encode(frame, packets);
  }

 private:
  std::vector<double>* out_;
};

struct ClipCase {
  const char* name;
  const char* file;
  int frames;
  const char* codec;  // for the skip message
};

}  // namespace

class MkvBFrameTest : public ::testing::TestWithParam<ClipCase> {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new LumaEncoder(&luma_));
    });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  /** Exports [fromUs, toUs) and returns false (skipped) without a decoder. */
  bool Export(const std::string& id, int64_t fromUs, int64_t toUs) {
    luma_.clear();
    const std::string path =
        std::string(::testing::TempDir()) + "sherpa_mkv_bframe_export.mp4";
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.audioSource = ExportAudioSource::None;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.fromUs = fromUs;
    opts.toUs = toUs;
    auto st = VideoExportSession::Run(id, path, "mp4", opts, nullptr, nullptr);
    unlink(path.c_str());
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      skip_ = st.errorMessage;
      return false;
    }
    EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    return st.ok;
  }

  std::vector<double> luma_;
  std::string skip_;
};

TEST_P(MkvBFrameTest, IndexIsInPresentationOrderWithEveryFrame) {
  const ClipCase c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const Timeline* tl = opened.value->timeline();
  ASSERT_EQ(tl->frameCount(), c.frames);
  for (int i = 0; i < c.frames; ++i) {
    SampleEntry s;
    ASSERT_TRUE(tl->Get(i, &s).ok);
    EXPECT_NEAR(static_cast<double>(s.ptsUs), i * 1000000.0 / 30, 1500.0)
        << "frame " << i;
  }
  // Decode order is the file order: the keyframe first, and every frame once.
  std::vector<bool> seen(static_cast<size_t>(c.frames), false);
  for (int d = 0; d < c.frames; ++d) {
    const int64_t p = tl->PresentationOfDecode(d);
    ASSERT_GE(p, 0);
    ASSERT_LT(p, c.frames);
    EXPECT_FALSE(seen[static_cast<size_t>(p)]) << "decode " << d;
    seen[static_cast<size_t>(p)] = true;
  }
  EXPECT_EQ(tl->PresentationOfDecode(0), 0);
  VideoRegistry::Instance().Release(opened.value->id());
}

TEST_P(MkvBFrameTest, ExportsEveryFrameInOrder) {
  const ClipCase c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  if (!Export(opened.value->id(), 0, -1)) {
    VideoRegistry::Instance().Release(opened.value->id());
    if (!skip_.empty()) GTEST_SKIP() << skip_;
    return;
  }
  ASSERT_EQ(static_cast<int>(luma_.size()), c.frames);
  EXPECT_NEAR(luma_.front(), ExpectedLuma(0), 4.0) << "first frame";
  EXPECT_NEAR(luma_.back(), ExpectedLuma(c.frames - 1), 4.0) << "last frame";
  for (int i = 0; i < c.frames; ++i) {
    EXPECT_NEAR(luma_[static_cast<size_t>(i)], ExpectedLuma(i), 4.0)
        << "frame " << i;
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

TEST_P(MkvBFrameTest, ExportsAMidClipRange) {
  const ClipCase c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  // Frames [37, 61): starts mid-GOP, ends mid-GOP of the next one.
  const int first = 37;
  const int count = 24;
  const int64_t fromUs = (static_cast<int64_t>(first) * 1000000 + 29) / 30;
  const int64_t toUs = (static_cast<int64_t>(first + count) * 1000000 + 29) / 30;
  if (!Export(opened.value->id(), fromUs, toUs)) {
    VideoRegistry::Instance().Release(opened.value->id());
    if (!skip_.empty()) GTEST_SKIP() << skip_;
    return;
  }
  ASSERT_EQ(static_cast<int>(luma_.size()), count);
  for (int i = 0; i < count; ++i) {
    EXPECT_NEAR(luma_[static_cast<size_t>(i)], ExpectedLuma(first + i), 4.0)
        << "frame " << first + i;
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

TEST_P(MkvBFrameTest, SingleFramesAtArbitraryTimes) {
  const ClipCase c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  // Not in order: a seek back, a forward jump, and a frame right after a key.
  const int picks[] = {47, 3, 31};
  for (int frame : picks) {
    if (frame >= c.frames) continue;
    FrameRequest req;
    // Mid-frame: Matroska pts are whole milliseconds, so a frame starts up to
    // 0.5 ms off its nominal time.
    req.ptsUs = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;
    req.mode = SeekMode::Accurate;
    auto lease = VideoFrameAccess::Acquire(opened.value->id(), req);
    if (!lease.ok() && lease.status.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(opened.value->id());
      GTEST_SKIP() << c.codec << " decoder missing";
    }
    ASSERT_TRUE(lease.ok()) << "frame " << frame << " " << lease.status.errorCode
                            << " " << lease.status.errorMessage;
    const auto& v = lease.value.view();
    EXPECT_EQ(v.frameIndex, frame);
    const double y = v.plane[0][static_cast<size_t>(v.height / 2) * v.stride[0] +
                                v.width / 2];
    EXPECT_NEAR(y, ExpectedLuma(frame), 4.0) << "frame " << frame;
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

INSTANTIATE_TEST_SUITE_P(
    Clips, MkvBFrameTest,
    ::testing::Values(ClipCase{"H264_3s", "mkv_h264_bf_3s.mkv", 90, "H.264"},
                      ClipCase{"H264_10s", "mkv_h264_bf_10s.mkv", 300, "H.264"},
                      ClipCase{"Hevc_3s", "mkv_hevc_bf_3s.mkv", 90, "HEVC"},
                      ClipCase{"Vp9WebM_3s", "webm_vp9_3s.webm", 90, "VP9"}),
    [](const ::testing::TestParamInfo<ClipCase>& i) { return std::string(i.param.name); });

// A clip whose index comes from the cues alone (one frame, or key frames only,
// so every frame is a cue): every frame is still found in the file.
class MkvCueOnlyTest : public MkvBFrameTest {};

TEST_P(MkvCueOnlyTest, EveryFrameIsDecodedAndExported) {
  const ClipCase c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  ASSERT_EQ(opened.value->timeline()->frameCount(), c.frames);
  for (int frame = 0; frame < c.frames; ++frame) {
    FrameRequest req;
    req.ptsUs = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;
    req.mode = SeekMode::Accurate;
    auto lease = VideoFrameAccess::Acquire(opened.value->id(), req);
    if (!lease.ok() && lease.status.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(opened.value->id());
      GTEST_SKIP() << c.codec << " decoder missing";
    }
    ASSERT_TRUE(lease.ok()) << "frame " << frame << " " << lease.status.errorCode
                            << " " << lease.status.errorMessage;
    const auto& v = lease.value.view();
    EXPECT_EQ(v.frameIndex, frame);
    EXPECT_NEAR(v.plane[0][static_cast<size_t>(v.height / 2) * v.stride[0] +
                           v.width / 2],
                ExpectedLuma(frame), 4.0)
        << "frame " << frame;
  }
  if (Export(opened.value->id(), 0, -1)) {
    ASSERT_EQ(static_cast<int>(luma_.size()), c.frames);
    for (int i = 0; i < c.frames; ++i) {
      EXPECT_NEAR(luma_[static_cast<size_t>(i)], ExpectedLuma(i), 4.0)
          << "frame " << i;
    }
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

INSTANTIATE_TEST_SUITE_P(
    Clips, MkvCueOnlyTest,
    ::testing::Values(ClipCase{"OneFrame", "mkv_h264_1frame.mkv", 1, "H.264"},
                      ClipCase{"AllKeyFrames", "mkv_h264_allkey.mkv", 5, "H.264"}),
    [](const ::testing::TestParamInfo<ClipCase>& i) { return std::string(i.param.name); });

// A still at a time is the frame nearest to it (the midpoint rule of a range),
// so a time rounded to whole milliseconds, which is usually a little before the
// frame it names, still lands on that frame.
TEST(NearestFrameAtTime, TimesSamplingPicksTheNearestFrame) {
  for (const char* file : {"av_clicks_aac.mp4", "mkv_h264_bf_3s.mkv"}) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(file));
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    const Timeline* tl = opened.value->timeline();
    struct Pick {
      int64_t tUs;
      int frame;
    };
    const Pick picks[] = {
        {0, 0},          {100000, 3},     {1016000, 30}, {1017000, 31},
        {1033000, 31},   {1233000, 37},   {1567000, 47}, {2500000, 75},
        {2990000, 89},   // the last frame
    };
    for (const auto& p : picks) {
      IterateRequest req;
      req.sampling = SamplingMode::Times;
      req.timesUs = {p.tUs};
      const auto sel = SelectPresentationIndices(*tl, req);
      ASSERT_EQ(sel.size(), 1u) << file << " t=" << p.tUs;
      EXPECT_EQ(sel[0], p.frame) << file << " t=" << p.tUs;
    }
    VideoRegistry::Instance().Release(opened.value->id());
  }
}
