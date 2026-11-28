#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

using namespace sherpa_onnx::codec;

namespace {

struct FakeBackend {
  std::string name;
};

Provider Hw(const char* name) {
  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Decode;
  p.codec = "h264";
  p.tier = Tier::Hardware;
  p.origin = Origin::Platform;
  p.name = name;
  p.caps.maxW = 1920;
  p.caps.maxH = 1088;
  return p;
}

Provider Sw(const char* name) {
  Provider p = Hw(name);
  p.tier = Tier::Software;
  return p;
}

Request CpuReq() {
  Request r;
  r.media = Media::Video;
  r.dir = Direction::Decode;
  r.use = Use::Cpu;
  r.stream.codec = "h264";
  r.stream.width = 1920;
  r.stream.height = 1080;
  r.policy = Policy::PreferHardware;
  r.ownerKey = "owner";
  return r;
}

}  // namespace

class CodecSelectorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    CodecRuntime::Instance().ResetForTest();
    CodecCaps::Instance().Init(2LL * 1024 * 1024 * 1024);
  }
  void TearDown() override { CodecRuntime::Instance().ResetForTest(); }
};

TEST_F(CodecSelectorTest, FallsBackWhenHwOpenFails) {
  CodecCatalog::Instance().Register(Hw("hw.dec"));
  CodecCatalog::Instance().Register(Sw("sw.dec"));
  auto result = Select<FakeBackend>(
      CpuReq(), CodecArbiter::Instance(),
      [](const Provider& p) -> Result<std::unique_ptr<FakeBackend>> {
        Result<std::unique_ptr<FakeBackend>> r;
        if (p.tier == Tier::Hardware) {
          r.status = Status::Fail("VIDEO_DECODER_UNAVAILABLE", "configure");
          return r;
        }
        r.value = std::make_unique<FakeBackend>();
        r.value->name = p.name;
        return r;
      });
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.decision.provider, "sw.dec");
  EXPECT_TRUE(result.decision.fellBack);
  EXPECT_EQ(result.decision.fallbackReason, Reason::ConfigureFailed);
}

TEST_F(CodecSelectorTest, ErrorCodeForSplitsBusyFromUnavailable) {
  Request cpu = CpuReq();
  EXPECT_STREQ(ErrorCodeFor(cpu, Reason::PoolFull, Tier::Hardware),
               kErrVideoDecoderBusy);
  EXPECT_STREQ(ErrorCodeFor(cpu, Reason::NotPresent, Tier::Hardware),
               kErrVideoDecoderUnavailable);
  EXPECT_STREQ(ErrorCodeFor(cpu, Reason::ConfigureFailed, Tier::Hardware),
               kErrVideoDecoderUnavailable);
  Request display = cpu;
  display.use = Use::Display;
  EXPECT_STREQ(ErrorCodeFor(display, Reason::PoolFull, Tier::Hardware),
               kErrPreviewDecoderBusy);
  Request enc = cpu;
  enc.dir = Direction::Encode;
  enc.use = Use::Export;
  EXPECT_STREQ(ErrorCodeFor(enc, Reason::PoolFull, Tier::Hardware),
               kErrVideoEncoderBusy);
  EXPECT_STREQ(ErrorCodeFor(enc, Reason::NotPresent, Tier::Hardware),
               kErrVideoEncoderUnavailable);
}

TEST_F(CodecSelectorTest, EmptyPlanSoftwareDisabled) {
  Provider p = Sw("ffmpeg.h264");
  p.available = false;
  p.unavailableReason = Reason::Disabled;
  CodecCatalog::Instance().Register(p);
  Request req = CpuReq();
  req.policy = Policy::Software;
  auto result = Select<FakeBackend>(
      req, CodecArbiter::Instance(),
      [](const Provider&) -> Result<std::unique_ptr<FakeBackend>> {
        return {};
      });
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status.errorCode, kErrVideoSwDecoderDisabled);
}

TEST_F(CodecSelectorTest, WaitMsWaitsForABusySlotAndDefaultStaysFailFast) {
  CodecCatalog::Instance().Register(Sw("sw.dec"));
  auto open = [](const Provider& p) -> Result<std::unique_ptr<FakeBackend>> {
    Result<std::unique_ptr<FakeBackend>> r;
    r.value = std::make_unique<FakeBackend>();
    r.value->name = p.name;
    return r;
  };
  const int max = CodecArbiter::Instance().Max(ResourceClass::SwVideoDecode);
  std::vector<Lease> held;
  for (int i = 0; i < max; ++i) {
    auto l = CodecArbiter::Instance().TryAcquire(ResourceClass::SwVideoDecode,
                                                 "busy" + std::to_string(i));
    ASSERT_TRUE(l.ok());
    held.push_back(std::move(l.value));
  }
  Request req = CpuReq();
  req.policy = Policy::Software;
  EXPECT_FALSE(Select<FakeBackend>(req, CodecArbiter::Instance(), open).ok());

  req.waitMs = 5000;
  std::thread releaser([&held] {
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    held.clear();
  });
  auto waited = Select<FakeBackend>(req, CodecArbiter::Instance(), open);
  releaser.join();
  EXPECT_TRUE(waited.ok());
}

// Real catalog of the Android emulator's only HEVC encoder (c2.android.hevc.encoder):
// 2..512 per side, 1024 blocks. 640x360 and 1280x720 exports were refused with
// just "unsupported-stream"; the error now names the limit.
TEST_F(CodecSelectorTest, UnsupportedStreamErrorNamesTheLimit) {
  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Encode;
  p.codec = "hevc";
  p.tier = Tier::Software;
  p.origin = Origin::Platform;
  p.name = "c2.android.hevc.encoder";
  p.caps.minW = 2;
  p.caps.minH = 2;
  p.caps.maxW = 512;
  p.caps.maxH = 512;
  p.caps.widthAlign = 2;
  p.caps.heightAlign = 2;
  p.caps.maxBlocks = 1024;
  CodecCatalog::Instance().Register(p);

  Request req;
  req.media = Media::Video;
  req.dir = Direction::Encode;
  req.use = Use::Export;
  req.stream.codec = "hevc";
  req.stream.width = 640;
  req.stream.height = 360;
  req.policy = Policy::PreferHardware;
  req.ownerKey = "export:vid";
  auto result = Select<FakeBackend>(
      req, CodecArbiter::Instance(),
      [](const Provider&) -> Result<std::unique_ptr<FakeBackend>> {
        return {};
      });
  ASSERT_FALSE(result.ok());
  // A size reject on a platform software encoder is "unavailable"; the
  // *_SW_ENCODER_DISABLED code is for a bundled codec missing from the build.
  EXPECT_EQ(result.status.errorCode, kErrVideoEncoderUnavailable);
  EXPECT_EQ(result.status.errorMessage,
            "unsupported-stream: c2.android.hevc.encoder max-width 640>512");

  req.stream.width = 1280;
  req.stream.height = 720;
  auto big = Select<FakeBackend>(
      req, CodecArbiter::Instance(),
      [](const Provider&) -> Result<std::unique_ptr<FakeBackend>> {
        return {};
      });
  ASSERT_FALSE(big.ok());
  EXPECT_EQ(big.status.errorMessage,
            "unsupported-stream: c2.android.hevc.encoder max-width 1280>512");
}

TEST_F(CodecSelectorTest, ErrorCodeForKeepsSwDisabledForAMissingBundledCodec) {
  Request enc = CpuReq();
  enc.dir = Direction::Encode;
  enc.use = Use::Export;
  for (Tier tier : {Tier::Hardware, Tier::Software}) {
    EXPECT_STREQ(ErrorCodeFor(enc, Reason::UnsupportedStream, tier),
                 kErrVideoEncoderUnavailable);
    EXPECT_STREQ(ErrorCodeFor(enc, Reason::ConfigureFailed, tier),
                 kErrVideoEncoderUnavailable);
    EXPECT_STREQ(ErrorCodeFor(enc, Reason::NotPresent, tier),
                 kErrVideoEncoderUnavailable);
  }
  EXPECT_STREQ(ErrorCodeFor(enc, Reason::Disabled, Tier::Software),
               kErrVideoSwEncoderDisabled);
  Request dec = CpuReq();
  for (Tier tier : {Tier::Hardware, Tier::Software}) {
    EXPECT_STREQ(ErrorCodeFor(dec, Reason::UnsupportedStream, tier),
                 kErrVideoDecoderUnavailable);
    EXPECT_STREQ(ErrorCodeFor(dec, Reason::ConfigureFailed, tier),
                 kErrVideoDecoderUnavailable);
  }
  EXPECT_STREQ(ErrorCodeFor(dec, Reason::Disabled, Tier::Software),
               kErrVideoSwDecoderDisabled);
}

// iOS 16: VideoToolbox's software encoder needs iOS 17.4, so a software H.264
// export has no encoder. The error said only "os-too-old"; it now names the
// provider, the codec and the OS version the provider needs.
TEST_F(CodecSelectorTest, OsTooOldErrorNamesProviderCodecAndMinimumOs) {
  Provider hw = Hw("vt.hw");
  hw.dir = Direction::Encode;
  hw.tier = Tier::Unknown;
  CodecCatalog::Instance().Register(hw);
  Provider sw = Sw("vt.sw");
  sw.dir = Direction::Encode;
  sw.available = false;
  sw.unavailableReason = Reason::OsTooOld;
  sw.minOs = "iOS 17.4";
  CodecCatalog::Instance().Register(sw);

  Request req = CpuReq();
  req.dir = Direction::Encode;
  req.use = Use::Export;
  req.policy = Policy::Software;
  auto result = Select<FakeBackend>(
      req, CodecArbiter::Instance(),
      [](const Provider&) -> Result<std::unique_ptr<FakeBackend>> {
        return {};
      });
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status.errorCode, kErrVideoEncoderUnavailable);
  EXPECT_EQ(result.status.errorMessage,
            "os-too-old: vt.sw h264 encode needs iOS 17.4");
}

// The image encoder's own empty plan (no Select) and the gated backends word
// it the same way.
TEST_F(CodecSelectorTest, EmptyPlanMessageNamesEveryOsTooOldProvider) {
  Attempt a;
  a.provider = "AndroidBitmap";
  a.reason = Reason::OsTooOld;
  a.detail = OsTooOldDetail("png", Direction::Encode, "Android API 30");
  EXPECT_EQ(EmptyPlanMessage(Reason::OsTooOld, {a}),
            "os-too-old: AndroidBitmap png encode needs Android API 30");
  EXPECT_EQ(OsTooOldMessage("AImageDecoder", "heic", Direction::Decode, "Android API 30"),
            "os-too-old: AImageDecoder heic decode needs Android API 30");
  EXPECT_EQ(OsTooOldDetail("h264", Direction::Decode, ""), "h264 decode needs a newer OS");
  // No detail: the bare reason, as before.
  Attempt bare;
  bare.provider = "x";
  bare.reason = Reason::NotPresent;
  EXPECT_EQ(EmptyPlanMessage(Reason::NotPresent, {bare}), "not-present");
}
