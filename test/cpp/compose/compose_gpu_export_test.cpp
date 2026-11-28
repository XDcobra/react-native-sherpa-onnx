// G5 host tests (no GPU): the export's decode-ahead and its output colour
// description.

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "compose/ColorStage.h"
#include "compose/DecodeAhead.h"
#include "decode/FakeDecoder.h"
#include "decode/MemoryPacketSource.h"
#include "synth.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

std::unique_ptr<MemoryPacketSource> Clip(int frames, int gop = 3) {
  auto src = std::make_unique<MemoryPacketSource>();
  test::FillIpp(src.get(), frames, gop, false);
  return src;
}

std::shared_ptr<DecoderBackend> Configured(const MemoryPacketSource& src) {
  auto dec = std::make_shared<FakeDecoderBackend>();
  EXPECT_TRUE(dec->Configure(src.track()).ok);
  return dec;
}

/** Fails every packet after `limit`, like a hardware decoder giving up midstream. */
class GivesUpAfter : public FakeDecoderBackend {
 public:
  explicit GivesUpAfter(int limit) : limit_(limit) {}
  Status Submit(const EncodedPacket& p) override {
    if (++submits_ > limit_) return Status::Fail(kErrDecodeFailed, "decoder gave up");
    return FakeDecoderBackend::Submit(p);
  }

 private:
  int limit_;
  int submits_ = 0;
};

std::vector<int64_t> TakeAll(DecodeAhead* ahead, size_t n) {
  std::vector<int64_t> got;
  for (size_t i = 0; i < n; ++i) {
    int64_t pres = -1;
    DecodedRawFrame f;
    Status st = ahead->Take(&pres, &f, 2'000'000);
    EXPECT_TRUE(st.ok) << st.errorMessage;
    if (!st.ok) break;
    EXPECT_EQ(f.presentationIndex, pres);
    EXPECT_EQ(f.view.y.data[0], FakeDecoderBackend::IdentityLuma(pres)) << "frame " << pres;
    got.push_back(pres);
    ahead->Bound();
  }
  return got;
}

}  // namespace

TEST(ComposeDecodeAhead, HandsOutTheSequenceInOrder) {
  auto src = Clip(12);
  std::vector<int64_t> seq;
  for (int64_t i = 0; i < 12; ++i) seq.push_back(i);
  DecodeAhead ahead(src.get(), &src->timeline(), Configured(*src), seq);
  ahead.Start();
  EXPECT_EQ(TakeAll(&ahead, seq.size()), seq);
  EXPECT_EQ(ahead.position(), seq.size());
  int64_t pres = 0;
  DecodedRawFrame f;
  EXPECT_EQ(ahead.Take(&pres, &f, 100'000).errorCode, kErrFrameOutOfRange);
}

TEST(ComposeDecodeAhead, SegmentsInAnyOrderAndRepeats) {
  auto src = Clip(20);
  const std::vector<int64_t> seq = {15, 16, 17, 0, 1, 1, 2, 9, 10, 3};
  DecodeAhead ahead(src.get(), &src->timeline(), Configured(*src), seq);
  ahead.Start();
  EXPECT_EQ(TakeAll(&ahead, seq.size()), seq);
  EXPECT_GT(ahead.seeks(), 0);
}

TEST(ComposeDecodeAhead, KeepsAtMostDepthFramesReady) {
  auto src = Clip(30);
  std::vector<int64_t> seq;
  for (int64_t i = 0; i < 30; ++i) seq.push_back(i);
  DecodeAhead::Options o;
  o.depth = 3;
  DecodeAhead ahead(src.get(), &src->timeline(), Configured(*src), seq, 0, o);
  ahead.Start();
  // A slow consumer: the thread fills up to the depth, never beyond.
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(ahead.maxReady(), 3u);
  EXPECT_EQ(TakeAll(&ahead, seq.size()).size(), seq.size());
  EXPECT_LE(ahead.maxReady(), 3u);
}

TEST(ComposeDecodeAhead, StartsMidSequence) {
  auto src = Clip(10);
  const std::vector<int64_t> seq = {0, 1, 2, 3, 4, 5, 6};
  DecodeAhead ahead(src.get(), &src->timeline(), Configured(*src), seq, 4);
  ahead.Start();
  EXPECT_EQ(TakeAll(&ahead, 3), (std::vector<int64_t>{4, 5, 6}));
}

TEST(ComposeDecodeAhead, FramesBeforeADecoderFailureStillComeOut) {
  auto src = Clip(12);
  auto dec = std::make_shared<GivesUpAfter>(5);
  ASSERT_TRUE(dec->Configure(src->track()).ok);
  std::vector<int64_t> seq;
  for (int64_t i = 0; i < 12; ++i) seq.push_back(i);
  DecodeAhead ahead(src.get(), &src->timeline(), dec, seq);
  ahead.Start();
  std::vector<int64_t> got;
  Status st = Status::Ok();
  for (;;) {
    int64_t pres = -1;
    DecodedRawFrame f;
    st = ahead.Take(&pres, &f, 2'000'000);
    if (!st.ok) break;
    got.push_back(pres);
    ahead.Bound();
  }
  EXPECT_EQ(st.errorCode, kErrDecodeFailed);
  ASSERT_GE(ahead.failedAt(), 0);
  EXPECT_EQ(static_cast<int64_t>(got.size()), ahead.failedAt())
      << "every frame before the failure, then the error";
  for (size_t i = 0; i < got.size(); ++i) EXPECT_EQ(got[i], static_cast<int64_t>(i));
}

TEST(ComposeDecodeAhead, StopWithFramesPendingReturns) {
  auto src = Clip(30);
  std::vector<int64_t> seq;
  for (int64_t i = 0; i < 30; ++i) seq.push_back(i);
  auto ahead = std::make_unique<DecodeAhead>(src.get(), &src->timeline(), Configured(*src), seq);
  ahead->Start();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  ahead->Stop();
  int64_t pres = 0;
  DecodedRawFrame f;
  EXPECT_EQ(ahead->Take(&pres, &f, 100'000).errorCode, kErrCancelled);
  ahead.reset();
}

namespace {

/** A decoder that takes no packet and gives no frame: every wait on it runs out. */
class StuckDecoder : public FakeDecoderBackend {
 public:
  Status Submit(const EncodedPacket&) override {
    return Status::Fail(kErrTryAgain, "input full");
  }
  bool ReceiveWait(DecodedRawFrame*, int64_t timeoutUs) override {
    std::this_thread::sleep_for(std::chrono::microseconds(timeoutUs));
    return false;
  }
};

std::shared_ptr<DecoderBackend> Stuck(const MemoryPacketSource& src) {
  auto dec = std::make_shared<StuckDecoder>();
  EXPECT_TRUE(dec->Configure(src.track()).ok);
  return dec;
}

int64_t MsSince(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t)
      .count();
}

}  // namespace

// X-11: the owner's cancel flag ends a wait on a stuck decoder within a few
// milliseconds (the wait inside the session runs for seconds, `Take`'s for
// ten of them).
TEST(ComposeDecodeAhead, ACancelEndsTheWaitOnAStuckDecoder) {
  auto src = Clip(10);
  std::atomic<bool> cancel{false};
  DecodeAhead::Options o;
  o.cancel = &cancel;
  DecodeAhead ahead(src.get(), &src->timeline(), Stuck(*src), {0, 1, 2, 3}, 0, o);
  ahead.Start();
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    cancel = true;
  });
  const auto t0 = std::chrono::steady_clock::now();
  int64_t pres = 0;
  DecodedRawFrame f;
  EXPECT_EQ(ahead.Take(&pres, &f, 10'000'000).errorCode, kErrCancelled);
  const int64_t ms = MsSince(t0);
  canceller.join();
  EXPECT_GE(ms, 55);
  EXPECT_LT(ms, 160) << "the cancel came at 60 ms";
  const auto t1 = std::chrono::steady_clock::now();
  ahead.Stop();
  EXPECT_LT(MsSince(t1), 100) << "the thread leaves its wait on the decoder";
}

// Stopping a decode-ahead whose thread waits on the decoder does not wait for
// the decoder's own bound (3 s of 20 ms slices).
TEST(ComposeDecodeAhead, StopDoesNotWaitForAStuckDecoder) {
  auto src = Clip(10);
  auto ahead = std::make_unique<DecodeAhead>(src.get(), &src->timeline(), Stuck(*src),
                                             std::vector<int64_t>{0, 1, 2, 3});
  ahead->Start();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  const auto t0 = std::chrono::steady_clock::now();
  ahead.reset();
  EXPECT_LT(MsSince(t0), 150);
}

// --- The output colour description (bug B: untagged sources had none) --------

namespace {

OutputColor ForTrack(ColorDescription tag, ColorMatrix inferred, ColorRange range) {
  VideoTrackInfo t;
  t.color = tag;
  t.matrix = inferred;
  t.range = range;
  OutputColor o = OutputColorForExport(t, range, true);
  CompleteOutputTag(&o);
  return o;
}

}  // namespace

TEST(ComposeExportColour, UntaggedSourcesGetWhatThePixelsAreConvertedTo) {
  // SD: BT.601 by size -> SMPTE 170M primaries and curve (MediaCodec's pairing).
  EXPECT_EQ(ForTrack({2, 2, 2, 0}, ColorMatrix::Bt601, ColorRange::Limited).tag,
            (ColorDescription{6, 6, 6, 1}));
  // HD: BT.709 by size.
  EXPECT_EQ(ForTrack({2, 2, 2, 0}, ColorMatrix::Bt709, ColorRange::Limited).tag,
            (ColorDescription{1, 1, 1, 1}));
  // A full-range decoder output of an untagged stream.
  EXPECT_EQ(ForTrack({2, 2, 2, 0}, ColorMatrix::Bt709, ColorRange::Full).tag,
            (ColorDescription{1, 1, 1, 2}));
}

TEST(ComposeExportColour, TaggedFieldsKeepTheirValues) {
  EXPECT_EQ(ForTrack({1, 1, 1, 1}, ColorMatrix::Bt709, ColorRange::Limited).tag,
            (ColorDescription{1, 1, 1, 1}));
  EXPECT_EQ(ForTrack({9, 18, 9, 2}, ColorMatrix::Bt2020, ColorRange::Full).tag,
            (ColorDescription{9, 18, 9, 2}));
  // A matrix alone: primaries and curve pair with it.
  EXPECT_EQ(ForTrack({2, 2, 1, 1}, ColorMatrix::Bt709, ColorRange::Limited).tag,
            (ColorDescription{1, 1, 1, 1}));
  // Primaries alone: the matrix the pipeline read the source with.
  EXPECT_EQ(ForTrack({1, 2, 2, 1}, ColorMatrix::Bt601, ColorRange::Limited).tag,
            (ColorDescription{1, 6, 6, 1}));
  // BT.2020 matrix alone.
  EXPECT_EQ(ForTrack({2, 2, 9, 1}, ColorMatrix::Bt2020, ColorRange::Limited).tag,
            (ColorDescription{9, 1, 9, 1}));
}

TEST(ComposeExportColour, EveryFieldIsSpecified) {
  for (ColorMatrix m : {ColorMatrix::Bt601, ColorMatrix::Bt709, ColorMatrix::Bt2020}) {
    for (ColorRange r : {ColorRange::Limited, ColorRange::Full}) {
      const ColorDescription t = ForTrack({2, 2, 2, 0}, m, r).tag;
      EXPECT_NE(t.primaries, 2);
      EXPECT_NE(t.transfer, 2);
      EXPECT_NE(t.matrix, 2);
      EXPECT_NE(t.range, 0);
    }
  }
}

namespace {

/**
 * Frames carry the flush generation they were decoded in, like MediaCodec
 * output buffers: a flush takes every buffer back, so a frame from before it
 * cannot be rendered any more.
 */
class FlushTracking : public FakeDecoderBackend {
 public:
  Status Flush() override {
    ++generation_;
    return FakeDecoderBackend::Flush();
  }
  bool Receive(DecodedRawFrame* out) override {
    if (!FakeDecoderBackend::Receive(out)) return false;
    out->gpuImage = std::make_shared<int>(generation_.load());
    return true;
  }
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override {
    if (!FakeDecoderBackend::ReceiveWait(out, timeoutUs)) return false;
    out->gpuImage = std::make_shared<int>(generation_.load());
    return true;
  }
  int generation() const { return generation_.load(); }

 private:
  std::atomic<int> generation_{0};
};

}  // namespace

TEST(ComposeDecodeAhead, ASeekWaitsUntilEveryFrameHandedOutWasBound) {
  auto src = Clip(30, 3);
  auto dec = std::make_shared<FlushTracking>();
  ASSERT_TRUE(dec->Configure(src->track()).ok);
  // Jumps back and forth: every new piece seeks (flushes).
  const std::vector<int64_t> seq = {20, 21, 22, 0, 1, 2, 12, 13, 3, 4};
  DecodeAhead ahead(src.get(), &src->timeline(), dec, seq);
  ahead.Start();
  for (size_t i = 0; i < seq.size(); ++i) {
    int64_t pres = -1;
    DecodedRawFrame f;
    ASSERT_TRUE(ahead.Take(&pres, &f, 2'000'000).ok);
    // A slow bind (a SurfaceTexture latch): the decoder may not flush meanwhile.
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    ASSERT_TRUE(f.gpuImage) << "frame " << pres;
    EXPECT_EQ(*std::static_pointer_cast<int>(f.gpuImage), dec->generation())
        << "frame " << pres << " went stale before it was bound";
    ahead.Bound();
  }
  EXPECT_GT(ahead.seekWaits(), 0);
}
