#include "core/DecodedFrameCache.h"
#include "core/MemoryBudget.h"
#include "decode/DecodeSession.h"
#include "decode/DecoderPool.h"
#include "decode/FakeDecoder.h"
#include "synth.h"

#include <atomic>
#include <algorithm>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using sherpa_onnx::video::test::FillIpp;

namespace {

struct SessionBundle {
  MemoryPacketSource source;
  std::shared_ptr<DecodedFrameCache> cache;
  std::shared_ptr<FakeDecoderBackend> decoder;
  std::unique_ptr<DecodeSession> session;

  SessionBundle() {
    FillIpp(&source, 45, 15, false);
    cache = std::make_shared<DecodedFrameCache>();
    decoder = std::make_shared<FakeDecoderBackend>();
    session = std::make_unique<DecodeSession>("vid_off_test", &source,
                                             &source.timeline(), cache,
                                             decoder);
  }
};

// The full-size NV12 key of frame `index` of test::FillIpp (33333 us apart).
CacheKey StoredKeyForTest(int64_t index) {
  CacheKey k;
  k.presentationIndex = index;
  k.ptsUs = index * 33333;
  return k;
}

FrameRequest Acc(int64_t ptsUs) {
  FrameRequest r;
  r.ptsUs = ptsUs;
  r.mode = SeekMode::Accurate;
  r.format = VideoPixelFormat::Nv12;
  return r;
}

}  // namespace

class DecodeSessionTest : public ::testing::Test {
 protected:
  void TearDown() override {
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    DecoderPool::Instance().CloseAll();
  }
};

TEST_F(DecodeSessionTest, FirstPacketMustBeKeyframe) {
  FakeDecoderBackend dec;
  VideoTrackInfo t = test::DefaultTrack();
  ASSERT_TRUE(dec.Configure(t).ok);
  auto p = FakeDecoderBackend::MakePacket(1, 33333, 33333, 0);
  auto st = dec.Submit(p);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecodeFailed);
}

TEST_F(DecodeSessionTest, AccurateReturnsExactPts) {
  SessionBundle b;
  auto lease = b.session->SeekAndAcquire(Acc(5 * 33333));
  ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().ptsUs, 5 * 33333);
  EXPECT_EQ(lease.value.view().frameIndex, 5);
  EXPECT_EQ(lease.value.view().plane[0][0], FakeDecoderBackend::IdentityLuma(5));
}

TEST_F(DecodeSessionTest, PtsOnlyOutputMapsViaTimeline) {
  SessionBundle b;
  b.decoder->setOmitPresentationIndex(true);
  auto lease = b.session->SeekAndAcquire(Acc(5 * 33333));
  ASSERT_TRUE(lease.ok()) << lease.status.errorCode << " "
                          << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().ptsUs, 5 * 33333);
  EXPECT_EQ(lease.value.view().frameIndex, 5);
}

TEST_F(DecodeSessionTest, KeyframeModeDecodesOneFrame) {
  SessionBundle b;
  FrameRequest r;
  r.ptsUs = 8 * 33333;
  r.mode = SeekMode::Keyframe;
  auto lease = b.session->SeekAndAcquire(r);
  ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().frameIndex, 0);
  EXPECT_EQ(b.decoder->submitCount(), 1);
}

TEST_F(DecodeSessionTest, DelayedDecoderLookaheadGetsFirstFrame) {
  SessionBundle b;
  b.decoder->setEmitDelay(3);
  auto lease = b.session->SeekAndAcquire(Acc(0));
  ASSERT_TRUE(lease.ok()) << lease.status.errorCode << " "
                          << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().frameIndex, 0);
  EXPECT_GE(b.decoder->submitCount(), 4);
}

TEST_F(DecodeSessionTest, SameGopForwardDoesNotFlush) {
  SessionBundle b;
  ASSERT_TRUE(b.session->SeekAndAcquire(Acc(2 * 33333)).ok());
  const int flushes = b.decoder->flushCount();
  const int submits = b.decoder->submitCount();
  ASSERT_TRUE(b.session->SeekAndAcquire(Acc(6 * 33333)).ok());
  EXPECT_TRUE(b.session->sameGopReuse());
  EXPECT_EQ(b.decoder->flushCount(), flushes);
  EXPECT_GT(b.decoder->submitCount(), submits);
}

TEST_F(DecodeSessionTest, ReleaseMidDecodeCancelled) {
  SessionBundle b;
  std::atomic<uint64_t> gen{1};
  b.session->SetGenerationSource([&] { return gen.load(); });

  class BumpSource : public PacketSource {
   public:
    MemoryPacketSource* inner = nullptr;
    std::atomic<uint64_t>* gen = nullptr;
    const VideoTrackInfo& track() const override { return inner->track(); }
    int64_t sampleCount() const override { return inner->sampleCount(); }
    Status GetSample(int64_t i, SampleEntry* o) const override {
      return inner->GetSample(i, o);
    }
    Status ReadPacket(int64_t i, EncodedPacket* o) override {
      auto st = inner->ReadPacket(i, o);
      if (inner->readCount() >= 2 && gen) {
        gen->store(99);
      }
      return st;
    }
  } bump;
  bump.inner = &b.source;
  bump.gen = &gen;
  DecodeSession sess("vid_off_test", &bump, &b.source.timeline(), b.cache,
                     b.decoder);
  sess.SetGenerationSource([&] { return gen.load(); });
  auto lease = sess.SeekAndAcquire(Acc(8 * 33333));
  ASSERT_FALSE(lease.ok());
  EXPECT_EQ(lease.status.errorCode, kErrCancelled);
}

TEST_F(DecodeSessionTest, GopReuseDecodedCountEqualsUniqueFrames) {
  SessionBundle b;
  ASSERT_TRUE(b.session->SeekAndAcquire(Acc(4 * 33333)).ok());
  const int first = b.decoder->submitCount();
  ASSERT_TRUE(b.session->SeekAndAcquire(Acc(4 * 33333)).ok());
  EXPECT_EQ(b.decoder->submitCount(), first);
  ASSERT_TRUE(b.session->SeekAndAcquire(Acc(3 * 33333)).ok());
  EXPECT_EQ(b.decoder->submitCount(), first);
}

namespace {

int64_t FakeFrameBytes() {
  const int w = FakeDecoderBackend::kDefaultWidth;
  const int h = FakeDecoderBackend::kDefaultHeight;
  return static_cast<int64_t>(AlignUp(w)) * h +
         static_cast<int64_t>(AlignUp(w)) * ((h + 1) / 2);
}

FrameRequest AccNv12(int64_t index) {
  FrameRequest r = Acc(index * 33333);
  r.applyTransform = false;
  return r;
}

}  // namespace

// At end of stream the decoder flushes its delayed frames in one burst. The
// frames emitted after the target must not evict it before it is acquired.
TEST_F(DecodeSessionTest, TargetPinnedAgainstBurstOutput) {
  MemoryBudget::Instance().SetLimitBytes(2 * FakeFrameBytes());
  SessionBundle b;
  b.decoder->setEmitDelay(4);
  for (int64_t i = 0; i < 45; ++i) {
    auto lease = b.session->SeekAndAcquire(AccNv12(i));
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, i);
    EXPECT_EQ(lease.value.view().plane[0][0],
              FakeDecoderBackend::IdentityLuma(i));
  }
  EXPECT_LE(MemoryBudget::Instance().usedBytes(),
            MemoryBudget::Instance().limitBytes());
}

// A frame the decoder already emitted can leave the cache before it is
// requested (eviction, memory pressure). The decoder will not emit it again,
// so the session has to decode it again instead of waiting for it.
TEST_F(DecodeSessionTest, EmittedThenEvictedFrameIsDecodedAgain) {
  SessionBundle b;
  b.decoder->setEmitDelay(4);
  {
    auto lease = b.session->SeekAndAcquire(AccNv12(41));
    ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
  }
  ASSERT_TRUE(b.cache->Contains(StoredKeyForTest(42)));
  b.cache->ShrinkToPinned();
  ASSERT_FALSE(b.cache->Contains(StoredKeyForTest(42)));
  auto lease = b.session->SeekAndAcquire(AccNv12(42));
  ASSERT_TRUE(lease.ok()) << lease.status.errorCode << " "
                          << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().frameIndex, 42);
  EXPECT_EQ(lease.value.view().plane[0][0], FakeDecoderBackend::IdentityLuma(42));
}

// A forward pass over several GOPs keeps feeding the decoder: no flush at a
// GOP boundary and every packet is submitted once.
TEST_F(DecodeSessionTest, SequentialPassDoesNotFlushAtGopBoundary) {
  SessionBundle b;
  b.decoder->setEmitDelay(4);
  for (int64_t i = 0; i < 45; ++i) {
    auto lease = b.session->SeekAndAcquire(AccNv12(i));
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, i);
  }
  EXPECT_EQ(b.decoder->flushCount(), 1);
  EXPECT_EQ(b.decoder->submitCount(), 45);
}

namespace {

/**
 * IBBP stream whose decoder emits in decode order, like VideoToolbox without
 * temporal reordering: I0 P3 B1 B2 P6 B4 B5 ... per GOP.
 */
void FillIbbpDecodeOrderOutput(MemoryPacketSource* src, int frames, int gop) {
  src->SetTrack(test::DefaultTrack());
  std::vector<int64_t> decodeOrder;
  for (int g = 0; g < frames; g += gop) {
    const int end = std::min(frames, g + gop);
    decodeOrder.push_back(g);
    int p = g;
    while (p + 1 < end) {
      const int next = std::min(p + 3, end - 1);
      decodeOrder.push_back(next);
      for (int b = p + 1; b < next; ++b) {
        decodeOrder.push_back(b);
      }
      p = next;
    }
  }
  std::vector<SampleEntry> samples(static_cast<size_t>(frames));
  std::vector<EncodedPacket> packets;
  for (size_t d = 0; d < decodeOrder.size(); ++d) {
    const int64_t pres = decodeOrder[d];
    SampleEntry& s = samples[static_cast<size_t>(pres)];
    s.ptsUs = pres * 33333;
    s.dtsUs = static_cast<int64_t>(d) * 33333 - 66666;
    const bool key = pres % gop == 0;
    const bool bFrame = !key && d > 0 && pres < decodeOrder[d - 1];
    s.flags = key ? kSampleKey : (bFrame ? kSampleNonRef : 0);
    packets.push_back(
        FakeDecoderBackend::MakePacket(pres, s.ptsUs, s.dtsUs, s.flags));
  }
  src->mutableTimeline()->AssignImmutable(std::move(samples));
  src->SetPackets(std::move(packets));
}

}  // namespace

// The session must not assume presentation-ordered output: a frame below the
// newest emitted one may still be on its way, so it is not decoded again.
TEST_F(DecodeSessionTest, DecodeOrderOutputDoesNotReseek) {
  MemoryPacketSource source;
  FillIbbpDecodeOrderOutput(&source, 45, 15);
  auto cache = std::make_shared<DecodedFrameCache>();
  auto decoder = std::make_shared<FakeDecoderBackend>();
  DecodeSession session("vid_off_test", &source, &source.timeline(), cache,
                        decoder);
  for (int64_t i = 0; i < 45; ++i) {
    FrameRequest r = AccNv12(i);
    r.retainInCache = false;
    auto lease = session.SeekAndAcquire(r);
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, i);
    EXPECT_EQ(lease.value.view().plane[0][0],
              FakeDecoderBackend::IdentityLuma(i));
  }
  EXPECT_EQ(decoder->flushCount(), 1);
  EXPECT_EQ(decoder->submitCount(), 45);
  EXPECT_EQ(cache->cachedCount(), 0);
}

// A decoder that reorders emits its first frame only after it has been fed
// `delay` more packets. The session has to keep feeding it instead of waiting
// on output that cannot come (MediaCodec behind a B-frame stream held back 8+
// packets before the first frame).
class DecodeSessionReorderDepthTest
    : public DecodeSessionTest,
      public ::testing::WithParamInterface<int> {};

TEST_P(DecodeSessionReorderDepthTest, FirstFrameArrivesWithoutTimeouts) {
  SessionBundle b;
  b.decoder->setEmitDelay(GetParam());
  auto lease = b.session->SeekAndAcquire(Acc(0));
  ASSERT_TRUE(lease.ok()) << lease.status.errorCode << " "
                          << lease.status.errorMessage;
  EXPECT_EQ(lease.value.view().frameIndex, 0);
  EXPECT_EQ(b.decoder->emptyWaits(), 0);
}

TEST_P(DecodeSessionReorderDepthTest, SequentialPassNeverWaitsOnOutput) {
  SessionBundle b;
  b.decoder->setEmitDelay(GetParam());
  for (int64_t i = 0; i < 45; ++i) {
    auto lease = b.session->SeekAndAcquire(AccNv12(i));
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, i);
  }
  // Each empty wait costs a real decoder its poll timeout (20 ms): ~2 per
  // frame was the 16 fps hardware export of a B-frame clip.
  EXPECT_EQ(b.decoder->emptyWaits(), 0);
  EXPECT_EQ(b.decoder->flushCount(), 1);
  EXPECT_EQ(b.decoder->submitCount(), 45);
}

INSTANTIATE_TEST_SUITE_P(Depth, DecodeSessionReorderDepthTest,
                         ::testing::Values(2, 4, 8, 16));

// The decoder's input queue is the bound on feeding: a full queue answers
// kErrTryAgain, the session collects output and offers the packet again.
TEST_F(DecodeSessionTest, FullDecoderInputQueueIsDrainedNotFatal) {
  SessionBundle b;
  b.decoder->setEmitDelay(6);
  b.decoder->setInputLimit(8);
  for (int64_t i = 0; i < 45; ++i) {
    auto lease = b.session->SeekAndAcquire(AccNv12(i));
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorCode << " "
                            << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().frameIndex, i);
  }
  EXPECT_EQ(b.decoder->submitCount(), 45);
}
