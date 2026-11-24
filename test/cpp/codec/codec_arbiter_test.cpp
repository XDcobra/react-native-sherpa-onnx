#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecEvents.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace sherpa_onnx::codec;

class CodecArbiterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetEventsForTest();
    CodecCaps::Instance().ResetForTest();
    CodecCaps::Instance().Init(2LL * 1024 * 1024 * 1024);
    CodecArbiter::Instance().ResetForTest();
  }
  void TearDown() override {
    CodecArbiter::Instance().ResetForTest();
    ResetEventsForTest();
  }
};

TEST_F(CodecArbiterTest, FailFastWhenFull) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "export_a");
  ASSERT_TRUE(a.ok());
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "export_b");
  ASSERT_FALSE(b.ok());
  EXPECT_EQ(b.status.errorCode, "pool-full");
}

TEST_F(CodecArbiterTest, RaIIReleaseAndSlotFreedOnce) {
  std::vector<std::string> events;
  SetEventSink([&](const std::string& json) { events.push_back(json); });
  {
    auto a = CodecArbiter::Instance().TryAcquire(
        ResourceClass::HwVideoDecodeCpu, "buf_a");
    ASSERT_TRUE(a.ok());
    EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeCpu),
              1);
  }
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeCpu), 0);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_NE(events[0].find("\"type\":\"slotFreed\""), std::string::npos);
  EXPECT_NE(events[0].find("hwVideoDecode"), std::string::npos);
}

TEST_F(CodecArbiterTest, ReenterSameOwnerDoesNotDoubleCount) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoDecodeCpu,
                                               "same");
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoDecodeCpu,
                                               "same");
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(b.ok());
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeCpu), 1);
  a.value.Reset();
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeCpu), 1);
  b.value.Reset();
  EXPECT_EQ(CodecArbiter::Instance().InUse(ResourceClass::HwVideoDecodeCpu), 0);
}

TEST_F(CodecArbiterTest, OverrideChangesMax) {
  ASSERT_TRUE(CodecCaps::Instance()
                  .SetOverride(ResourceClass::HwVideoEncode, 2)
                  .ok);
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "e1");
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "e2");
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(b.ok());
  auto c = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "e3");
  ASSERT_FALSE(c.ok());
}

TEST_F(CodecArbiterTest, FallbackEventDeduped) {
  std::vector<std::string> events;
  SetEventSink([&](const std::string& json) { events.push_back(json); });
  Decision d;
  d.tier = Tier::Software;
  d.origin = Origin::Bundled;
  d.provider = "stb";
  d.fellBack = true;
  d.fallbackReason = Reason::OsTooOld;
  d.fallbackCode = kErrImageHwDecoderUnavailable;
  EmitFallback("img_off", Use::Cpu, d);
  EmitFallback("img_off", Use::Cpu, d);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_NE(events[0].find("\"type\":\"fallback\""), std::string::npos);
}

TEST_F(CodecArbiterTest, WaiterWakesWhenALeaseIsReleased) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "holder");
  ASSERT_TRUE(a.ok());
  std::thread releaser([&a] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    a.value.Reset();
  });
  const auto t0 = std::chrono::steady_clock::now();
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "waiter", 5000);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  releaser.join();
  EXPECT_TRUE(b.ok());
  EXPECT_LT(ms, 2000) << "woken by the release, not by the timeout";
}

TEST_F(CodecArbiterTest, WaiterTimesOutWithPoolFullWhenNothingIsReleased) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "holder");
  ASSERT_TRUE(a.ok());
  const auto t0 = std::chrono::steady_clock::now();
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "waiter", 80);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  ASSERT_FALSE(b.ok());
  EXPECT_EQ(b.status.errorCode, "pool-full");
  EXPECT_GE(ms, 70);
}

TEST_F(CodecArbiterTest, FailFastCallersDoNotWait) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "holder");
  ASSERT_TRUE(a.ok());
  const auto t0 = std::chrono::steady_clock::now();
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "other");
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  EXPECT_FALSE(b.ok());
  EXPECT_LT(ms, 40);
}

TEST_F(CodecArbiterTest, WaiterOtherClassIsNotWokenIntoAFullPool) {
  auto a = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "holder");
  auto c = CodecArbiter::Instance().TryAcquire(ResourceClass::SwVideoEncode,
                                               "other_class");
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(c.ok());
  std::thread releaser([&c] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    c.value.Reset();  // frees a different class: the waiter keeps waiting
  });
  auto b = CodecArbiter::Instance().TryAcquire(ResourceClass::HwVideoEncode,
                                               "waiter", 120);
  releaser.join();
  EXPECT_FALSE(b.ok());
}
