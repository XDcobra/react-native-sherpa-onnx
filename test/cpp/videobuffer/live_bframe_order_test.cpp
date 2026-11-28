// A live buffer fed a B-frame stream: the packets arrive in decode order, the
// presentation times go back and forth. Its timeline is in presentation order
// like an offline one (the same file opened offline is the oracle): seeks,
// frames at a time, the newest frame, eviction of whole GOPs, the export and
// the end of a finished buffer (the live edge, the seekable end and the
// timeline's end are one value).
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
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "preview/VideoFeeder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

// Frame N of the mkv fixtures has flat luma 16 + (N*7)%220 at 30 fps.
constexpr const char* kMkv10s = "test/fixtures/videobuffer/mkv_h264_bf_10s.mkv";
constexpr int kMkv10sFrames = 300;
constexpr const char* kMp45s = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";

double ExpectedLuma(int frame) { return 16 + (frame * 7) % 220; }

double CenterLuma(const VideoFrameView& v) {
  return v.plane[0][static_cast<size_t>(v.height / 2) * v.stride[0] + v.width / 2];
}

/** Mean luma of every exported frame, in the order the encoder receives them. */
class LumaEncoder : public FakeEncoder {
 public:
  explicit LumaEncoder(std::vector<double>* out) : out_(out) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* packets) override {
    const auto& nv = frame.nv12;
    out_->push_back(nv.y.data[static_cast<size_t>(nv.height / 2) * nv.y.stride +
                              nv.width / 2]);
    return FakeEncoder::Encode(frame, packets);
  }

 private:
  std::vector<double>* out_;
};

}  // namespace

class LiveBFrameOrder : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new LumaEncoder(&luma_));
    });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 2);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
  }
  void TearDown() override {
    for (const auto& id : ids_) VideoRegistry::Instance().Release(id);
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  std::shared_ptr<VideoEntry> Offline(const char* path) {
    auto r = VideoRegistry::Instance().CreateOfflineFromFile(path);
    EXPECT_TRUE(r.ok()) << r.status.errorMessage;
    if (!r.ok()) return nullptr;
    ids_.push_back(r.value->id());
    return r.value;
  }

  std::shared_ptr<LiveVideoEntry> Live(int64_t ringSeconds = 30,
                                       SpoolRetentionMode spool = SpoolRetentionMode::None,
                                       double maxSeconds = 0) {
    LiveVideoOptions lo;
    lo.ringUs = ringSeconds * 1000000;
    lo.spool.mode = spool;
    lo.spool.maxSeconds = maxSeconds;
    if (spool == SpoolRetentionMode::MaxSeconds) lo.spool.segmentSeconds = 1;
    auto r = VideoRegistry::Instance().CreateLive(lo);
    EXPECT_TRUE(r.ok());
    ids_.push_back(r.value->id());
    return r.value;
  }

  /** The whole file into a live buffer at once (decode order), not finished. */
  std::shared_ptr<LiveVideoEntry> Ingested(const char* path, int64_t ringSeconds = 30,
                                           SpoolRetentionMode spool = SpoolRetentionMode::None,
                                           double maxSeconds = 0) {
    auto live = Live(ringSeconds, spool, maxSeconds);
    LiveIngestOptions fast;
    fast.includeAudio = false;
    const Status st = LiveIngest::Run(path, live.get(), fast);
    EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    return live;
  }

  std::vector<double> luma_;
  std::vector<std::string> ids_;
};

TEST_F(LiveBFrameOrder, TheTimelineIsInPresentationOrderWhileRecordingAndWhenFinished) {
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  const Timeline* ft = file->timeline();
  const int64_t n = ft->frameCount();
  ASSERT_EQ(n, kMkv10sFrames);
  auto live = Live();
  const VideoTrackInfo& track = file->packets()->track();
  ASSERT_TRUE(live->SetCodecConfig(track.codec, track.codecConfig, track).ok);
  std::vector<int64_t> arrived;
  int checked = 0;
  for (int64_t d = 0; d < n; ++d) {
    EncodedPacket pkt;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &pkt).ok);
    ASSERT_TRUE(live->AppendPacket(pkt).ok);
    arrived.push_back(pkt.ptsUs);
    std::vector<int64_t> sorted = arrived;
    std::sort(sorted.begin(), sorted.end());
    const Timeline* lt = live->timeline();
    ASSERT_EQ(lt->frameCount(), d + 1);
    // Every prefix: the frames so far in presentation order, the newest one
    // is the latest of them, the edge one frame after it.
    for (int64_t i = 0; i <= d; ++i) {
      SampleEntry s;
      ASSERT_TRUE(lt->Get(i, &s).ok);
      if (s.ptsUs != sorted[static_cast<size_t>(i)]) {
        ADD_FAILURE() << "after " << d + 1 << " packets, index " << i << " is "
                      << s.ptsUs << ", expected " << sorted[static_cast<size_t>(i)];
        ++checked;
        break;
      }
    }
    EXPECT_EQ(live->NewestFramePtsUs(), sorted.back()) << "after " << d + 1 << " packets";
    const int64_t edge = live->LiveEdgeUs();
    EXPECT_GT(edge, sorted.back());
    EXPECT_LE(edge, sorted.back() + 33334) << "after " << d + 1 << " packets";
    if (checked > 5) break;  // the first ones say it all
  }
  ASSERT_TRUE(live->Finish().ok);
  const Timeline* lt = live->timeline();
  for (int64_t i = 0; i < n; ++i) {
    SampleEntry a;
    SampleEntry b;
    ASSERT_TRUE(lt->Get(i, &a).ok);
    ASSERT_TRUE(ft->Get(i, &b).ok);
    ASSERT_EQ(a.ptsUs, b.ptsUs) << "presentation index " << i;
    EXPECT_EQ(a.flags & kSampleKey, b.flags & kSampleKey) << "presentation index " << i;
  }
  // Decode order is the order the packets came in.
  for (int64_t d = 0; d < n; ++d) {
    EncodedPacket a;
    EncodedPacket b;
    ASSERT_TRUE(live->ReadPacket(d, &a).ok) << d;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &b).ok) << d;
    EXPECT_EQ(a.ptsUs, b.ptsUs) << "decode index " << d;
    SampleEntry s;
    ASSERT_TRUE(live->GetSample(d, &s).ok);
    EXPECT_EQ(s.ptsUs, b.ptsUs) << "decode index " << d;
    EXPECT_EQ(lt->DecodeIndexOf(lt->PresentationOfDecode(d)), d);
  }
}

TEST_F(LiveBFrameOrder, SeekLookupsFindTheSameFrameAsTheFile) {
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  auto live = Ingested(kMkv10s);
  ASSERT_TRUE(live->Finish().ok);
  const Timeline* ft = file->timeline();
  const Timeline* lt = live->timeline();
  int bad = 0;
  for (int64_t t = -20000; t < 10'050'000 && bad < 5; t += 4999) {
    const int64_t fa = ft->SampleAtPts(t);
    const int64_t la = lt->SampleAtPts(t);
    const int64_t fm = ft->FirstSampleAtOrAfterMid(t);
    const int64_t lm = lt->FirstSampleAtOrAfterMid(t);
    const int64_t fk = ft->ClosestKeyframe(t);
    const int64_t lk = lt->ClosestKeyframe(t);
    bool atEdgeF = false;
    bool atEdgeL = false;
    const int64_t fn = ft->NeighborSample(t, 1, &atEdgeF);
    const int64_t ln = lt->NeighborSample(t, 1, &atEdgeL);
    if (fa != la || fm != lm || fk != lk || fn != ln || atEdgeF != atEdgeL ||
        ft->KeyframeAtOrBefore(fa) != lt->KeyframeAtOrBefore(la)) {
      ADD_FAILURE() << "t=" << t << " covering " << la << " (file " << fa << ") mid " << lm
                    << " (file " << fm << ") closest key " << lk << " (file " << fk
                    << ") next " << ln << " (file " << fn << ")";
      ++bad;
    }
  }
}

TEST_F(LiveBFrameOrder, APreviewSeekLandsOnTheFrameNearestToTheTarget) {
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  auto live = Ingested(kMkv10s);
  // While it still records, and after the finish.
  for (int pass = 0; pass < 2; ++pass) {
    for (int frame : {2, 4, 31, 47, 151, 296, 298}) {
      const int64_t t = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;  // mid-frame
      preview::VideoFeeder onFile(file, nullptr);
      onFile.Start(t, SeekMode::Accurate, 1);
      preview::VideoFeeder onLive(live, nullptr);
      onLive.Start(t, SeekMode::Accurate, 1);
      SampleEntry s;
      ASSERT_TRUE(file->timeline()->Get(frame, &s).ok);
      EXPECT_EQ(onFile.targetUs(), s.ptsUs) << "file, frame " << frame;
      EXPECT_EQ(onLive.targetUs(), s.ptsUs) << (pass == 0 ? "recording" : "finished")
                                            << ", frame " << frame;
    }
    ASSERT_TRUE(live->Finish().ok || pass == 1);
  }
}

TEST_F(LiveBFrameOrder, AFrameAtATimeIsTheFrameShownThen) {
  auto live = Ingested(kMkv10s);
  ASSERT_TRUE(live->Finish().ok);
  for (int frame : {47, 3, 31, 1, 2, 150, 298, 299}) {
    FrameRequest req;
    req.ptsUs = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;
    req.mode = SeekMode::Accurate;
    auto lease = VideoFrameAccess::Acquire(live->id(), req);
    if (!lease.ok() && lease.status.errorCode == kErrSwDecoderDisabled) {
      GTEST_SKIP() << "H.264 decoder missing";
    }
    ASSERT_TRUE(lease.ok()) << "frame " << frame << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    const auto& v = lease.value.view();
    EXPECT_EQ(v.frameIndex, frame);
    EXPECT_NEAR(CenterLuma(v), ExpectedLuma(frame), 4.0) << "frame " << frame;
  }
}

TEST_F(LiveBFrameOrder, AFrameAtTheRecordingTailStaysRightWhenTheFramesBeforeItArrive) {
  // A frame decoded while the B-frames before it have not arrived yet: once
  // they do, its position in the timeline moves, and each of them is still
  // the frame at its own time.
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  auto live = Live();
  const VideoTrackInfo& track = file->packets()->track();
  ASSERT_TRUE(live->SetCodecConfig(track.codec, track.codecConfig, track).ok);
  const Timeline* ft = file->timeline();
  // The first reference frame (after a few GOPs) that arrives before frames
  // that are shown before it.
  int64_t until = -1;
  for (int64_t d = 60; d + 1 < ft->frameCount(); ++d) {
    EncodedPacket a;
    EncodedPacket b;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &a).ok);
    ASSERT_TRUE(file->packets()->ReadPacket(d + 1, &b).ok);
    if (b.ptsUs < a.ptsUs) {
      until = d;
      break;
    }
  }
  ASSERT_GE(until, 0) << "the fixture has B-frames";
  auto append = [&](int64_t from, int64_t to) {
    for (int64_t d = from; d <= to; ++d) {
      EncodedPacket pkt;
      ASSERT_TRUE(file->packets()->ReadPacket(d, &pkt).ok);
      ASSERT_TRUE(live->AppendPacket(pkt).ok);
    }
  };
  append(0, until);
  auto frameAt = [&](int frame) {
    FrameRequest req;
    req.ptsUs = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;
    req.mode = SeekMode::Accurate;
    return VideoFrameAccess::Acquire(live->id(), req);
  };
  EncodedPacket tail;
  ASSERT_TRUE(file->packets()->ReadPacket(until, &tail).ok);
  const int tailFrame = static_cast<int>(file->timeline()->SampleAtPts(tail.ptsUs));
  {
    auto lease = frameAt(tailFrame);
    if (!lease.ok() && lease.status.errorCode == kErrSwDecoderDisabled) {
      GTEST_SKIP() << "H.264 decoder missing";
    }
    ASSERT_TRUE(lease.ok()) << lease.status.errorCode << " " << lease.status.errorMessage;
    EXPECT_NEAR(CenterLuma(lease.value.view()), ExpectedLuma(tailFrame), 4.0)
        << "the newest frame " << tailFrame;
  }
  append(until + 1, until + 12);
  for (int frame = tailFrame - 3; frame <= tailFrame; ++frame) {
    auto lease = frameAt(frame);
    ASSERT_TRUE(lease.ok()) << "frame " << frame << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, frame);
    EXPECT_NEAR(CenterLuma(lease.value.view()), ExpectedLuma(frame), 4.0) << "frame " << frame;
  }
}

TEST_F(LiveBFrameOrder, TheExportOfAFinishedBufferHasEveryFrameInOrder) {
  auto live = Ingested(kMkv10s);
  ASSERT_TRUE(live->Finish().ok);
  luma_.clear();
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_live_bframe_export.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.bitrate = 500000;
  opts.audioSource = ExportAudioSource::None;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st = VideoExportSession::Run(live->id(), path, "mp4", opts, nullptr, nullptr);
  unlink(path.c_str());
  if (!st.ok && st.errorCode == kErrSwDecoderDisabled) GTEST_SKIP() << st.errorMessage;
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(static_cast<int>(luma_.size()), kMkv10sFrames);
  int bad = 0;
  for (int i = 0; i < kMkv10sFrames && bad < 5; ++i) {
    if (std::fabs(luma_[static_cast<size_t>(i)] - ExpectedLuma(i)) > 4.0) {
      ADD_FAILURE() << "exported frame " << i << " luma " << luma_[static_cast<size_t>(i)]
                    << ", expected " << ExpectedLuma(i);
      ++bad;
    }
  }
}

TEST_F(LiveBFrameOrder, AFinishedBufferHasOneEnd) {
  for (const char* path : {kMp45s, kMkv10s}) {
    auto live = Ingested(path);
    ASSERT_TRUE(live->Finish().ok);
    const VideoBufferInfo info = live->Info();
    const Timeline* lt = live->timeline();
    const int64_t n = lt->frameCount();
    const int64_t end = lt->endUs();
    EXPECT_EQ(end, info.liveEdgeUs) << path;
    EXPECT_EQ(end, info.seekableRange.endUs) << path;
    EXPECT_EQ(end, live->LiveEdgeUs()) << path;
    // One frame after the latest one (the mkv's pts are whole milliseconds:
    // its shortest step is 33 ms, and 9.967 s + 33 ms is its 10 s).
    const int64_t afterLatest = end - live->NewestFramePtsUs();
    EXPECT_GE(afterLatest, 33000) << path;
    EXPECT_LE(afterLatest, 33334) << path;
    // The range up to the end holds every frame, and one frame back from the
    // end holds the last one only.
    IterateRequest all;
    all.startUs = lt->startUs();
    all.endUs = end;
    EXPECT_EQ(static_cast<int64_t>(SelectPresentationIndices(*lt, all).size()), n) << path;
    IterateRequest last;
    last.startUs = end - 33333;
    last.endUs = end;
    const auto lastIdx = SelectPresentationIndices(*lt, last);
    ASSERT_EQ(lastIdx.size(), 1u) << path;
    EXPECT_EQ(lastIdx.front(), n - 1) << path;
  }
}

TEST_F(LiveBFrameOrder, TheRingEvictsWholeGopsAndEndsAtTheNewestFrame) {
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  auto live = Live(/*ringSeconds=*/2);
  const VideoTrackInfo& track = file->packets()->track();
  ASSERT_TRUE(live->SetCodecConfig(track.codec, track.codecConfig, track).ok);
  // While it records: the ring ends at the newest frame, and it is evicted
  // once what it holds (oldest to newest frame) spans more than 2 s.
  int64_t newest = 0;
  int bad = 0;
  for (int64_t d = 0; d < kMkv10sFrames; ++d) {
    EncodedPacket pkt;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &pkt).ok);
    ASSERT_TRUE(live->AppendPacket(pkt).ok);
    newest = std::max(newest, pkt.ptsUs);
    const VideoBufferInfo now = live->Info();
    if (bad < 5 && (now.ringRange.endUs != newest ||
                    now.ringRange.endUs - now.ringRange.startUs > 2'000'000)) {
      ADD_FAILURE() << "after " << d + 1 << " packets the ring is [" << now.ringRange.startUs
                    << ", " << now.ringRange.endUs << "], the newest frame " << newest;
      ++bad;
    }
  }
  const VideoBufferInfo info = live->Info();
  ASSERT_GT(info.ringEvictedFrames, 0);
  SampleEntry lastFrame;
  ASSERT_TRUE(file->timeline()->Get(kMkv10sFrames - 1, &lastFrame).ok);
  EXPECT_EQ(info.ringRange.endUs, lastFrame.ptsUs) << "the newest frame, not the last to arrive";
  EXPECT_LE(info.ringRange.endUs - info.ringRange.startUs, 2'000'000);
  // The ring starts on a keyframe: what it holds is seekable from there.
  const int64_t first = live->timeline()->SampleAtPts(info.ringRange.startUs);
  SampleEntry key;
  ASSERT_TRUE(live->timeline()->Get(first, &key).ok);
  EXPECT_EQ(key.ptsUs, info.ringRange.startUs);
  EXPECT_NE(key.flags & kSampleKey, 0u);
  EXPECT_EQ(info.seekableRange.startUs, info.ringRange.startUs);
  EXPECT_EQ(info.seekableRange.endUs, info.liveEdgeUs);
  // Every packet the ring still holds is the file's packet at that decode
  // index; the ones before are gone.
  const int64_t firstDecode = info.ringEvictedFrames;
  for (int64_t d = 0; d < kMkv10sFrames; ++d) {
    EncodedPacket a;
    const Status st = live->ReadPacket(d, &a);
    if (d < firstDecode) {
      EXPECT_FALSE(st.ok) << "decode index " << d << " was evicted";
      continue;
    }
    ASSERT_TRUE(st.ok) << "decode index " << d;
    EncodedPacket b;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &b).ok);
    EXPECT_EQ(a.ptsUs, b.ptsUs) << "decode index " << d;
  }
  // A frame the ring holds decodes to itself.
  for (int frame : {kMkv10sFrames - 40, kMkv10sFrames - 2}) {
    FrameRequest req;
    req.ptsUs = (static_cast<int64_t>(frame) * 2 + 1) * 1000000 / 60;
    req.mode = SeekMode::Accurate;
    auto lease = VideoFrameAccess::Acquire(live->id(), req);
    if (!lease.ok() && lease.status.errorCode == kErrSwDecoderDisabled) {
      GTEST_SKIP() << "H.264 decoder missing";
    }
    ASSERT_TRUE(lease.ok()) << "frame " << frame << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    EXPECT_NEAR(CenterLuma(lease.value.view()), ExpectedLuma(frame), 4.0) << "frame " << frame;
  }
}

TEST_F(LiveBFrameOrder, AMaxSecondsSpoolEndsAtTheNewestFrame) {
  auto file = Offline(kMkv10s);
  ASSERT_TRUE(file);
  auto live = Live(/*ringSeconds=*/1, SpoolRetentionMode::MaxSeconds, 3.0);
  const VideoTrackInfo& track = file->packets()->track();
  ASSERT_TRUE(live->SetCodecConfig(track.codec, track.codecConfig, track).ok);
  int64_t newest = 0;
  int bad = 0;
  for (int64_t d = 0; d < kMkv10sFrames; ++d) {
    EncodedPacket pkt;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &pkt).ok);
    ASSERT_TRUE(live->AppendPacket(pkt).ok);
    newest = std::max(newest, pkt.ptsUs);
    const VideoBufferInfo now = live->Info();
    if (bad < 5 && now.spoolRange.endUs != newest) {
      ADD_FAILURE() << "after " << d + 1 << " packets the spool ends at "
                    << now.spoolRange.endUs << ", the newest frame " << newest;
      ++bad;
    }
  }
  const VideoBufferInfo info = live->Info();
  ASSERT_TRUE(info.hasActiveSpool);
  SampleEntry lastFrame;
  ASSERT_TRUE(file->timeline()->Get(kMkv10sFrames - 1, &lastFrame).ok);
  EXPECT_EQ(info.spoolRange.endUs, lastFrame.ptsUs) << "the newest frame, not the last to arrive";
  EXPECT_GE(info.spoolRange.endUs - info.spoolRange.startUs, 3'000'000);
  EXPECT_LT(info.spoolRange.startUs, info.ringRange.startUs);
  EXPECT_EQ(info.seekableRange.startUs, info.spoolRange.startUs);
  // What the spool still holds reads back as the file's packets.
  int read = 0;
  for (int64_t d = 0; d < kMkv10sFrames; ++d) {
    EncodedPacket a;
    if (!live->ReadPacket(d, &a).ok) continue;
    EncodedPacket b;
    ASSERT_TRUE(file->packets()->ReadPacket(d, &b).ok);
    EXPECT_EQ(a.ptsUs, b.ptsUs) << "decode index " << d;
    ++read;
  }
  EXPECT_GE(read, 90);
  EXPECT_LT(read, kMkv10sFrames);
  live->Finish();
}
