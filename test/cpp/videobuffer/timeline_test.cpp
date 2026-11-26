#include "core/Timeline.h"

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

using sherpa_onnx::video::kSampleKey;
using sherpa_onnx::video::kSampleNonRef;
using sherpa_onnx::video::SampleEntry;
using sherpa_onnx::video::Timeline;

namespace {

SampleEntry Make(int64_t pts, int64_t dts, uint32_t flags) {
  SampleEntry s;
  s.ptsUs = pts;
  s.dtsUs = dts;
  s.flags = flags;
  s.size = 10;
  return s;
}

void CfrGop(Timeline* t, int frames, int gop, int64_t durUs) {
  std::vector<SampleEntry> v;
  v.reserve(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    uint32_t f = (i % gop == 0) ? kSampleKey : 0;
    v.push_back(Make(i * durUs, i * durUs, f));
  }
  t->AssignImmutable(std::move(v));
}

}  // namespace

TEST(Timeline, SampleAtPtsBoundaries) {
  Timeline t;
  CfrGop(&t, 10, 5, 33333);
  EXPECT_EQ(t.SampleAtPts(0), 0);
  EXPECT_EQ(t.SampleAtPts(33332), 0);
  EXPECT_EQ(t.SampleAtPts(33333), 1);
  EXPECT_EQ(t.SampleAtPts(9 * 33333), 9);
  EXPECT_EQ(t.SampleAtPts(9 * 33333 + 1000), 9);
}

TEST(Timeline, NeighborSample) {
  Timeline t;
  CfrGop(&t, 10, 5, 33333);
  bool atEdge = true;
  EXPECT_EQ(t.NeighborSample(0, 1, &atEdge), 1);
  EXPECT_FALSE(atEdge);
  EXPECT_EQ(t.NeighborSample(33333, -1, &atEdge), 0);
  EXPECT_FALSE(atEdge);
  EXPECT_EQ(t.NeighborSample(0, -1, &atEdge), 0);
  EXPECT_TRUE(atEdge);
  EXPECT_EQ(t.NeighborSample(9 * 33333, 1, &atEdge), 9);
  EXPECT_TRUE(atEdge);
  EXPECT_EQ(t.NeighborSample(33332, 1, &atEdge), 1);
  EXPECT_FALSE(atEdge);
}

TEST(Timeline, KeyframeAtOrBefore) {
  Timeline t;
  CfrGop(&t, 12, 4, 1000);
  EXPECT_EQ(t.KeyframeAtOrBefore(0), 0);
  EXPECT_EQ(t.KeyframeAtOrBefore(3), 0);
  EXPECT_EQ(t.KeyframeAtOrBefore(4), 4);
  EXPECT_EQ(t.KeyframeAtOrBefore(11), 8);
}

TEST(Timeline, ClosestKeyframe) {
  Timeline t;
  CfrGop(&t, 12, 4, 1000);
  EXPECT_EQ(t.ClosestKeyframe(0), 0);
  EXPECT_EQ(t.ClosestKeyframe(1500), 0);   // closer to 0 than 4000
  EXPECT_EQ(t.ClosestKeyframe(3500), 4);
}

TEST(Timeline, VfrAndBframesPtsNeqDts) {
  Timeline t;
  // Presentation order: I (pts0) , B (pts1000, dts2000), P (pts2000, dts1000)
  std::vector<SampleEntry> v;
  v.push_back(Make(0, 0, kSampleKey));
  v.push_back(Make(1000, 2000, 0));
  v.push_back(Make(2000, 1000, 0));
  t.AssignImmutable(std::move(v));
  EXPECT_EQ(t.SampleAtPts(1000), 1);
  EXPECT_EQ(t.SampleAtPts(1500), 1);
  EXPECT_EQ(t.DecodeIndexOf(2), 1);  // P decoded before B
  EXPECT_EQ(t.DecodeIndexOf(1), 2);
}

TEST(Timeline, OutOfRange) {
  Timeline t;
  CfrGop(&t, 2, 2, 1000);
  SampleEntry s;
  EXPECT_FALSE(t.Get(-1, &s).ok);
  EXPECT_FALSE(t.Get(2, &s).ok);
}

TEST(Timeline, KeyframeTimes) {
  Timeline t;
  CfrGop(&t, 10, 5, 1000);
  auto times = t.KeyframeTimes(0, 100000, 8);
  ASSERT_EQ(times.size(), 2u);
  EXPECT_EQ(times[0], 0);
  EXPECT_EQ(times[1], 5000);
}

TEST(Timeline, LiveAppendChunked) {
  Timeline t;
  for (int i = 0; i < 2000; ++i) {
    t.Append(Make(i * 1000, i * 1000, i % 30 == 0 ? kSampleKey : 0));
  }
  EXPECT_EQ(t.frameCount(), 2000);
  EXPECT_EQ(t.KeyframeAtOrBefore(1999) % 30, 0);
}

TEST(Timeline, EditListOffset) {
  Timeline t;
  std::vector<SampleEntry> v;
  v.push_back(Make(100000, 100000, kSampleKey));
  v.push_back(Make(133333, 133333, 0));
  t.AssignImmutable(std::move(v));
  EXPECT_EQ(t.startUs(), 100000);
  EXPECT_EQ(t.SampleAtPts(100000), 0);
  EXPECT_EQ(t.SampleAtPts(120000), 0);
}

namespace {

// Decode order I0 P3 B1 B2 P6 B4 B5: what a live producer delivers.
constexpr int kBOrder[] = {0, 3, 1, 2, 6, 4, 5};

void AppendBFrames(Timeline* t, bool dtsIsPts) {
  for (int i = 0; i < 7; ++i) {
    const int64_t pts = kBOrder[i] * 1000;
    t->Append(Make(pts, dtsIsPts ? pts : (i - 1) * 1000, i == 0 ? kSampleKey : 0));
  }
}

}  // namespace

TEST(Timeline, LiveAppendKeepsPresentationOrderWithBFrames) {
  Timeline t;
  AppendBFrames(&t, false);
  ASSERT_EQ(t.frameCount(), 7);
  for (int p = 0; p < 7; ++p) {
    SampleEntry s;
    ASSERT_TRUE(t.Get(p, &s).ok);
    EXPECT_EQ(s.ptsUs, p * 1000) << "presentation index " << p;
  }
  EXPECT_EQ(t.SampleAtPts(2500), 2);
  EXPECT_EQ(t.SampleAtPts(6500), 6);
  EXPECT_EQ(t.FirstSampleAtOrAfterMid(3400), 3);
  EXPECT_EQ(t.FirstSampleAtOrAfterMid(5600), 6);
  EXPECT_EQ(t.KeyframeAtOrBefore(5), 0);
  EXPECT_EQ(t.endUs(), 7000);
}

TEST(Timeline, LiveDecodeOrderIsTheArrivalOrderWhateverTheDts) {
  // A producer whose dts are its pts (or missing): the packets still decode
  // in the order they came, not sorted by those dts.
  for (bool dtsIsPts : {false, true}) {
    Timeline t;
    AppendBFrames(&t, dtsIsPts);
    for (int d = 0; d < 7; ++d) {
      EXPECT_EQ(t.PresentationOfDecode(d), kBOrder[d]) << "decode " << d << " dts=pts " << dtsIsPts;
      EXPECT_EQ(t.DecodeIndexOf(kBOrder[d]), d) << "decode " << d << " dts=pts " << dtsIsPts;
    }
  }
}

TEST(Timeline, AnEightSecondLiveTimelineEndsAtEightSeconds) {
  // 30 fps rounded to whole microseconds: steps of 33333 and 33334. A live
  // timeline ends one frame interval (the shortest recent step) after its
  // latest frame; an offline one keeps its last step (values unchanged).
  Timeline live;
  std::vector<SampleEntry> v;
  for (int i = 0; i < 240; ++i) {
    const int64_t pts = std::llround(i * 1e6 / 30);
    live.Append(Make(pts, pts, i % 30 == 0 ? kSampleKey : 0));
    v.push_back(Make(pts, pts, i % 30 == 0 ? kSampleKey : 0));
  }
  EXPECT_EQ(live.endUs(), 8'000'000);
  EXPECT_EQ(live.FirstSampleAtOrAfterMid(8'000'000), 240);
  EXPECT_EQ(live.FirstSampleAtOrAfterMid(7'983'333), 239);
  Timeline offline;
  offline.AssignImmutable(std::move(v));
  EXPECT_EQ(offline.endUs(), 8'000'001);
}

TEST(Timeline, ALiveTimelineAfterAGapEndsOneFrameAfterItsLatestFrame) {
  Timeline t;
  for (int i = 0; i <= 60; ++i) {
    t.Append(Make(i * 33333, i * 33333, i == 0 ? kSampleKey : 0));
  }
  t.Append(Make(90 * 33333, 90 * 33333, kSampleKey));
  EXPECT_EQ(t.endUs(), 91 * 33333);
}
