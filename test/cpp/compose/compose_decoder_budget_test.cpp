// E24 decoder budget: how many decoders of a stream a device runs at once
// (`getMaxConcurrentVideoDecoders`) from its hardware numbers, software cores
// and RAM, and the plan of a composition's sources against it: hardware while
// the summed load fits, then software, else a clear failure with the limit.
// The device numbers are a Galaxy A03's (Unisoc T606): OMX.sprd.h264.decoder,
// 10 instances, measured 191 fps at 1280x720 and 89 fps at 1920x1088
// (media_codecs_performance.xml), 2.6 GB RAM, 8 cores.

#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "compose/DecoderBudget.h"
#include "compose/SceneBuilder.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

HardwareDecodeCapacity A03(const DecodeStream& s) {
  HardwareDecodeCapacity c;
  if (s.codec != "h264" && s.codec != "hevc") return c;
  c.present = true;
  c.instances = 10;
  const int64_t px = static_cast<int64_t>(s.width) * s.height;
  c.fps = px <= 1280 * 736 ? 191 : px <= 1920 * 1088 ? 89 : 0;
  c.source = "measured";
  return c;
}

class Budget : public ::testing::Test {
 protected:
  void SetUp() override {
    DecoderBudget::Instance().ResetForTest();
    DecoderBudget::Instance().SetHardwareCapacity(A03);
    DecoderBudget::Instance().SetDevice(2608792LL * 1024, 8);
  }
  void TearDown() override { DecoderBudget::Instance().ResetForTest(); }
};

DecodeStream S(int w, int h, double fps = 30, const char* codec = "h264") {
  DecodeStream s;
  s.codec = codec;
  s.width = w;
  s.height = h;
  s.fps = fps;
  return s;
}

SourceUse Use(int source, DecodeStream s, int64_t first, int64_t past) {
  SourceUse u;
  u.source = source;
  u.stream = s;
  u.first = first;
  u.past = past;
  return u;
}

}  // namespace

TEST_F(Budget, MaxConcurrentFromTheMeasuredRateTheInstancesCoresAndMemory) {
  const DecoderCount c720 = DecoderBudget::Instance().MaxConcurrent(S(1280, 720));
  EXPECT_EQ(c720.hardware, 6) << "191 fps / 30";
  EXPECT_EQ(c720.software, 2) << "8 cores / 4";
  EXPECT_EQ(c720.max, 8);
  const DecoderCount c1080 = DecoderBudget::Instance().MaxConcurrent(S(1920, 1080));
  EXPECT_EQ(c1080.hardware, 2) << "89 fps / 30";
  EXPECT_EQ(c1080.software, 1);
  EXPECT_EQ(c1080.max, 3);
  const DecoderCount c4k = DecoderBudget::Instance().MaxConcurrent(S(3840, 2160));
  EXPECT_EQ(c4k.hardware, 1) << "no rate known at 4K: one hardware decoder";
  EXPECT_EQ(c4k.software, 0);
  EXPECT_EQ(c4k.byMemory, 1) << "192 MB on a 3 GB device";
  EXPECT_EQ(c4k.max, 1);
  const DecoderCount vp9 = DecoderBudget::Instance().MaxConcurrent(S(1280, 720, 30, "vp9"));
  EXPECT_EQ(vp9.hardware, 0) << "no hardware decoder in this table";
  EXPECT_EQ(vp9.max, 2);
  const DecoderCount p60 = DecoderBudget::Instance().MaxConcurrent(S(1280, 720, 60));
  EXPECT_EQ(p60.hardware, 3);
}

TEST_F(Budget, ThreeLayersOf720pAreHardware) {
  DecoderPlan plan;
  ASSERT_TRUE(DecoderBudget::Instance()
                  .Plan({Use(1, S(1280, 720), 0, 300), Use(2, S(1280, 720), 0, 300),
                         Use(3, S(1280, 720), 0, 300)},
                        &plan)
                  .ok);
  ASSERT_EQ(plan.tiers.size(), 3u);
  for (DecodeTier t : plan.tiers) EXPECT_EQ(t, DecodeTier::Hardware);
  EXPECT_EQ(plan.peakDecoders, 3);
  EXPECT_NEAR(plan.peakHardwareLoad, 90.0 / 191.0, 1e-9);
}

TEST_F(Budget, OverTheHardwareRateTheRestIsSoftwareThenItFailsWithTheLimit) {
  std::vector<SourceUse> uses;
  for (int i = 0; i < 8; ++i) uses.push_back(Use(i + 1, S(1280, 720), 0, 100));
  DecoderPlan plan;
  ASSERT_TRUE(DecoderBudget::Instance().Plan(uses, &plan).ok);
  int hw = 0;
  for (DecodeTier t : plan.tiers) hw += t == DecodeTier::Hardware ? 1 : 0;
  EXPECT_EQ(hw, 6);
  EXPECT_EQ(plan.peakSoftware, 2);
  uses.push_back(Use(9, S(1280, 720), 50, 100));
  const Status st = DecoderBudget::Instance().Plan(uses, &plan);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderBudget);
  EXPECT_NE(st.errorMessage.find("decodes 9 videos at once"), std::string::npos) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("runs 8"), std::string::npos) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("output frame 50"), std::string::npos) << st.errorMessage;
}

TEST_F(Budget, OneAfterAnotherReusesTheDecoders) {
  std::vector<SourceUse> uses;
  for (int i = 0; i < 20; ++i) uses.push_back(Use(i + 1, S(1920, 1080), i * 60, i * 60 + 70));
  DecoderPlan plan;
  ASSERT_TRUE(DecoderBudget::Instance().Plan(uses, &plan).ok);
  EXPECT_EQ(plan.peakDecoders, 2) << "each overlaps only its neighbour (opened ahead)";
  for (DecodeTier t : plan.tiers) EXPECT_EQ(t, DecodeTier::Hardware);
}

TEST_F(Budget, OtherCompositionsReservationsCount) {
  DecoderPlan a;
  ASSERT_TRUE(DecoderBudget::Instance()
                  .Plan({Use(0, S(1920, 1080), 0, 10), Use(1, S(1920, 1080), 0, 10)}, &a)
                  .ok);
  DecoderBudget::Instance().Reserve("preview:1", a);
  DecoderPlan b;
  ASSERT_TRUE(DecoderBudget::Instance().Plan({Use(0, S(1920, 1080), 0, 10)}, &b).ok);
  EXPECT_EQ(b.tiers[0], DecodeTier::Software) << "the hardware is the preview's";
  const Status st = DecoderBudget::Instance().Plan(
      {Use(0, S(1920, 1080), 0, 10), Use(1, S(1920, 1080), 0, 10)}, &b);
  ASSERT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("held by another preview or export"), std::string::npos)
      << st.errorMessage;
  DecoderBudget::Instance().Release("preview:1");
  EXPECT_TRUE(DecoderBudget::Instance()
                  .Plan({Use(0, S(1920, 1080), 0, 10), Use(1, S(1920, 1080), 0, 10)}, &b)
                  .ok);
}

TEST_F(Budget, MemoryBoundsLargeStreams) {
  DecoderBudget::Instance().SetHardwareCapacity([](const DecodeStream&) {
    HardwareDecodeCapacity c;
    c.present = true;
    c.instances = 16;
    c.fps = 1000;
    return c;
  });
  DecoderPlan plan;
  const Status st = DecoderBudget::Instance().Plan(
      {Use(1, S(3840, 2160), 0, 10), Use(2, S(3840, 2160), 0, 10)}, &plan);
  ASSERT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("memory"), std::string::npos) << st.errorMessage;
}

TEST_F(Budget, UnknownDeviceStillRunsOneDecoder) {
  DecoderBudget::Instance().SetHardwareCapacity(nullptr);
  const DecoderCount c = DecoderBudget::Instance().MaxConcurrent(S(3840, 2160));
  EXPECT_EQ(c.max, 1);
  EXPECT_EQ(c.limitedBy, "minimum");
}

// X-7: planning and reserving are one step. Compositions planned at the same
// time cannot all take the last decoders (each saw them free with a separate
// `Plan` and `Reserve`).
TEST_F(Budget, ConcurrentPlansCannotAllTakeTheLastDecoders) {
  DecoderBudget::Instance().SetHardwareCapacity(nullptr);  // software only: 2 decoders at 720p
  constexpr int kThreads = 8;
  std::atomic<int> ok{0};
  std::atomic<int> refused{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&, i] {
      while (!go.load()) std::this_thread::yield();
      DecoderPlan plan;
      const Status st = DecoderBudget::Instance().PlanAndReserve(
          "job:" + std::to_string(i), {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)},
          &plan);
      (st.ok ? ok : refused)++;
      if (!st.ok) EXPECT_EQ(st.errorCode, kErrDecoderBudget);
    });
  }
  go = true;
  for (auto& t : threads) t.join();
  EXPECT_EQ(ok.load(), 1) << "two software decoders: one composition of two";
  EXPECT_EQ(refused.load(), kThreads - 1);
  EXPECT_EQ(DecoderBudget::Instance().Totals().software, 2);
  EXPECT_EQ(DecoderBudget::Instance().Totals().owners, 1);
}

TEST_F(Budget, AFailedPlanAndReserveHoldsNothingAndTheOwnersOldHoldIsReplaced) {
  DecoderBudget::Instance().SetHardwareCapacity(nullptr);
  DecoderPlan a;
  ASSERT_TRUE(DecoderBudget::Instance()
                  .PlanAndReserve("a", {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)}, &a)
                  .ok);
  DecoderPlan b;
  const Status st = DecoderBudget::Instance().PlanAndReserve(
      "b", {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)}, &b);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderBudget);
  EXPECT_EQ(DecoderBudget::Instance().Totals().owners, 1) << "nothing was held for b";
  // The owner's own reservation is replaced, not counted against its new plan.
  EXPECT_TRUE(DecoderBudget::Instance()
                  .PlanAndReserve("a", {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)}, &a)
                  .ok);
  EXPECT_EQ(DecoderBudget::Instance().Totals().software, 2);
}

TEST_F(Budget, ALoneSourceIsCountedEvenWhereTheDeviceIsOver) {
  DecoderBudget::Instance().SetHardwareCapacity(nullptr);
  DecoderPlan a;
  ASSERT_TRUE(DecoderBudget::Instance()
                  .PlanAndReserve("a", {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)}, &a)
                  .ok);
  // Both software decoders are held: a lone source (a plain preview, a still)
  // still runs, and a composition planned after it counts it.
  DecoderPlan one;
  ASSERT_TRUE(DecoderBudget::Instance().PlanAndReserve("one", {Use(0, S(1280, 720), 0, 10)}, &one).ok);
  EXPECT_EQ(DecoderBudget::Instance().Totals().decoders(), 3);
  DecoderBudget::Instance().Release("a");
  DecoderPlan c;
  const Status st = DecoderBudget::Instance().PlanAndReserve(
      "c", {Use(0, S(1280, 720), 0, 10), Use(1, S(1280, 720), 0, 10)}, &c);
  ASSERT_FALSE(st.ok) << "the lone source holds one of the two";
  EXPECT_NE(st.errorMessage.find("held by another preview or export"), std::string::npos)
      << st.errorMessage;
  DecoderBudget::Instance().Release("one");
  EXPECT_EQ(DecoderBudget::Instance().Totals().owners, 0);
}
