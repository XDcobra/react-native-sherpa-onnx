// G5 host tests (no GPU): the export's decode-ahead and its output colour
// description.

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
