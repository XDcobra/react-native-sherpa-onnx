#include "MemoryPressure.h"
#include "VideoFrameAccess.h"
#include "VideoRegistry.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderPool.h"
#include "synth.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using sherpa_onnx::video::test::FillIpp;

class MemoryPressureTest : public ::testing::Test {
 protected:
  void TearDown() override {
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    DecoderPool::Instance().CloseAll();
  }

  std::shared_ptr<OfflineVideoEntry> MakeClipWithCachedFrames() {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), 15, 15, false);
    auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
    for (int64_t pts : {0, 33333, 66666}) {
      FrameRequest req;
      req.ptsUs = pts;
      auto lease = VideoFrameAccess::Acquire(e->id(), req);
      EXPECT_TRUE(lease.ok()) << lease.status.errorMessage;
    }  // leases end here: the frames stay cached, unpinned
    return e;
  }
};

TEST(MemoryPressureLevel, AndroidTrimLevelsMapToTwoSdkLevels) {
  // UI hidden, RUNNING_MODERATE/LOW/CRITICAL, BACKGROUND, MODERATE.
  for (int level : {5, 10, 15, 20, 40, 60}) {
    EXPECT_EQ(MemoryPressureLevelFromAndroidTrim(level),
              MemoryPressureLevel::Moderate)
        << level;
  }
  // COMPLETE and onLowMemory (reported as 80).
  EXPECT_EQ(MemoryPressureLevelFromAndroidTrim(80),
            MemoryPressureLevel::Critical);
  EXPECT_STREQ(MemoryPressureLevelName(MemoryPressureLevel::Moderate),
               "moderate");
  EXPECT_STREQ(MemoryPressureLevelName(MemoryPressureLevel::Critical),
               "critical");
}

TEST(MemoryPressureLevel, FreedBytesNeverNegative) {
  MemoryPressureReport r;
  r.frameCacheBytesBefore = 100;
  r.frameCacheBytesAfter = 150;
  EXPECT_EQ(r.frameCacheBytesFreed(), 0);
  r.frameCacheBytesAfter = 40;
  EXPECT_EQ(r.frameCacheBytesFreed(), 60);
}

TEST_F(MemoryPressureTest, ModerateDropsFramesAndKeepsTheSession) {
  auto e = MakeClipWithCachedFrames();
  ASSERT_GT(e->cache()->residentBytes(), 0);
  const int64_t before = e->cache()->residentBytes();

  const auto report =
      VideoRegistry::Instance().OnMemoryPressure(MemoryPressureLevel::Moderate);

  EXPECT_GE(report.videoBuffers, 1);
  EXPECT_GE(report.frameCacheBytesBefore, before);
  EXPECT_EQ(e->cache()->residentBytes(), 0);
  EXPECT_GT(report.frameCacheBytesFreed(), 0);
  EXPECT_EQ(report.decodeSessionsDropped, 0);
  EXPECT_FALSE(report.idleDecodersClosed);
  EXPECT_EQ(report.budgetUsedBytes, MemoryBudget::Instance().usedBytes());
  EXPECT_EQ(report.budgetLimitBytes, MemoryBudget::Instance().limitBytes());
  EXPECT_LE(report.budgetUsedBytes, before);
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(MemoryPressureTest, CriticalAlsoDropsSessionsAndIdleDecoders) {
  auto e = MakeClipWithCachedFrames();
  const auto report =
      VideoRegistry::Instance().OnMemoryPressure(MemoryPressureLevel::Critical);
  EXPECT_EQ(e->cache()->residentBytes(), 0);
  EXPECT_GE(report.decodeSessionsDropped, 1);
  EXPECT_TRUE(report.idleDecodersClosed);
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(MemoryPressureTest, PinnedFramesSurviveTheDrop) {
  auto e = MakeClipWithCachedFrames();
  FrameRequest req;
  req.ptsUs = 0;
  auto lease = VideoFrameAccess::Acquire(e->id(), req);
  ASSERT_TRUE(lease.ok());
  VideoRegistry::Instance().OnMemoryPressure(MemoryPressureLevel::Critical);
  EXPECT_TRUE(lease.value.valid());
  EXPECT_GT(e->cache()->residentBytes(), 0);
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(MemoryPressureTest, NoBuffersStillReportsCriticalDecoderClose) {
  const auto report =
      VideoRegistry::Instance().OnMemoryPressure(MemoryPressureLevel::Critical);
  EXPECT_TRUE(report.idleDecodersClosed);
  const auto mod =
      VideoRegistry::Instance().OnMemoryPressure(MemoryPressureLevel::Moderate);
  EXPECT_FALSE(mod.idleDecodersClosed);
}
