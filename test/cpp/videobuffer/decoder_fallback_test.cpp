// Decoder selection and fallback with real FFmpeg decode and fake platform
// (MediaCodec-like) decoders: software must mean FFmpeg, and a platform decoder
// that cannot decode must hand over to FFmpeg once instead of timing out.
#ifdef HAVE_FFMPEG

#include "OfflineVideoEntry.h"
#include "VideoFrameAccess.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "preview/DisplayDecoderChoice.h"

#include <atomic>
#include <cmath>
#include <fstream>
#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
namespace codec = sherpa_onnx::codec;
namespace preview = sherpa_onnx::video::preview;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) {
  std::ifstream in(p);
  return in.good();
}

/** Mean of the luma plane of a decoded NV12 frame. */
double MeanLuma(const VideoFrameView& v) {
  double sum = 0;
  for (int y = 0; y < v.height; ++y) {
    for (int x = 0; x < v.width; ++x) {
      sum += v.plane[0][static_cast<size_t>(y) * v.stride[0] + x];
    }
  }
  return sum / (static_cast<double>(v.width) * v.height);
}

double MeanChroma(const VideoFrameView& v) {
  double sum = 0;
  const int w = v.width & ~1;
  const int h = v.height / 2;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      sum += v.plane[1][static_cast<size_t>(y) * v.stride[1] + x];
    }
  }
  return sum / (static_cast<double>(w) * h);
}

double ExpectedLuma(int i) { return 16 + (i * 7) % 220; }

enum class FakeMode {
  /** Configure ok, accepts packets, never emits a frame (Google tiny-clip case). */
  Silent,
  /** Configure ok, Submit fails like a MediaCodec without input buffers. */
  InputBufferFail,
  /** VideoToolbox after the background: Submit answers "invalid-session". Only the first
   *  instance loses its session; a decoder opened again is silent. */
  SessionLostFirst,
  /** Every instance loses its session at once. */
  SessionLostAlways,
};

class FakeMediaCodec : public DecoderBackend {
 public:
  FakeMediaCodec(FakeMode mode, std::atomic<int>* opened)
      : mode_(mode), opened_(opened) {}
  Status Configure(const VideoTrackInfo&) override {
    instance_ = ++*opened_;
    return Status::Ok();
  }
  Status Submit(const EncodedPacket&) override {
    ++submit_;
    if (mode_ == FakeMode::SessionLostAlways ||
        (mode_ == FakeMode::SessionLostFirst && instance_ == 1)) {
      return Status::Fail(kDecoderSessionLostCode, "vt session");
    }
    if (mode_ == FakeMode::InputBufferFail) {
      return Status::Fail(kErrDecodeFailed, "input buffer");
    }
    return Status::Ok();
  }
  Status Flush() override {
    ++flush_;
    return Status::Ok();
  }
  bool Receive(DecodedRawFrame*) override { return false; }
  void Close() override {}
  int submitCount() const override { return submit_; }
  int flushCount() const override { return flush_; }

 private:
  FakeMode mode_;
  std::atomic<int>* opened_;
  int instance_ = 0;
  int submit_ = 0;
  int flush_ = 0;
};

class DecoderFallbackTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    codec::CodecCatalog::Instance().Clear();
    RegisterBundledVideoSwDecoders();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
    codec::CodecArbiter::Instance().ResetForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    hwOpened_ = 0;
    swOpened_ = 0;
    SetNamedDecoderOpener([this](const std::string& name)
                              -> std::unique_ptr<DecoderBackend> {
      if (name == "mc.hw") {
        return std::make_unique<FakeMediaCodec>(hwMode_, &hwOpened_);
      }
      if (name.rfind("OMX.google.", 0) == 0) {
        return std::make_unique<FakeMediaCodec>(FakeMode::Silent, &swOpened_);
      }
      return nullptr;
    });
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    SetNamedDecoderOpener({});
    codec::CodecCatalog::Instance().Clear();
    codec::CodecArbiter::Instance().ResetForTest();
    MemoryBudget::Instance().ResetUsedForTest();
  }

  /** A hardware decoder row, like Kotlin registers: 8-bit, size limits. */
  void RegisterHw(const char* codecName, int minW, int minH) {
    RegisterNamedVideoCodec("mc.hw", codecName, false, true, minW, minH, 4096,
                            4096, 2, 2, 0, 16, 16, 4, 0);
  }
  /** The Google software decoder row: platform origin, software tier. */
  void RegisterGoogleSw(const char* codecName) {
    RegisterNamedVideoCodec((std::string("OMX.google.") + codecName + ".decoder").c_str(),
                            codecName, false, false, 0, 0, 4096,
                            4096, 2, 2, 0, 16, 16, 4, 0);
  }

  std::shared_ptr<OfflineVideoEntry> Open(const char* fixture,
                                          codec::Policy policy) {
    const std::string path = Fixture(fixture);
    EXPECT_TRUE(Exists(path)) << path;
    auto r = VideoRegistry::Instance().CreateOfflineFromFile(path);
    EXPECT_TRUE(r.ok()) << r.status.errorMessage;
    if (!r.ok()) return nullptr;
    r.value->SetDecodePolicy(policy);
    return r.value;
  }

  /** Walk every frame; check delivery and identity luma. Returns frame count. */
  int IterateAll(const std::shared_ptr<OfflineVideoEntry>& e, int expected) {
    IterateRequest req;
    req.sampling = SamplingMode::All;
    req.format = VideoPixelFormat::Nv12;
    req.applyTransform = true;
    auto it = VideoFrameAccess::Iterate(e->id(), req);
    EXPECT_TRUE(it.ok());
    if (!it.ok()) return -1;
    int n = 0;
    while (!it.value.done()) {
      auto lease = it.value.Next();
      EXPECT_TRUE(lease.ok()) << "frame " << n << ": " << lease.status.errorCode
                              << " " << lease.status.errorMessage;
      if (!lease.ok()) return n;
      EXPECT_NEAR(MeanLuma(lease.value.view()), ExpectedLuma(n), 3.0)
          << "frame " << n;
      ++n;
    }
    EXPECT_EQ(n, expected);
    return n;
  }

  FakeMode hwMode_ = FakeMode::Silent;
  std::atomic<int> hwOpened_{0};
  std::atomic<int> swOpened_{0};
};

}  // namespace

// Software on Android means the bundled FFmpeg decoder, not a platform
// software codec. The Google decoder is registered, ranks as platform
// software, and never emits frame 0 for a 16x32 stream.
TEST_F(DecoderFallbackTest, SoftwarePolicyUsesFfmpegNotPlatformSoftware) {
  RegisterHw("h264", 64, 64);  // skipped by size
  RegisterGoogleSw("h264");
  auto e = Open("h264_16x32.mp4", codec::Policy::Software);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.h264");
  EXPECT_EQ(swOpened_.load(), 0);
  VideoRegistry::Instance().Release(e->id());
}

// A hardware row that is skipped by capability, then the default policy:
// FFmpeg again, no platform software codec in between.
TEST_F(DecoderFallbackTest, PreferHardwareSkippedByCapabilityUsesFfmpeg) {
  RegisterHw("h264", 64, 64);
  RegisterGoogleSw("h264");
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.h264");
  EXPECT_EQ(hwOpened_.load(), 0);
  EXPECT_EQ(swOpened_.load(), 0);
  VideoRegistry::Instance().Release(e->id());
}

// A hardware decoder that configures but never emits: the decode session
// falls back to FFmpeg once and delivers every frame.
TEST_F(DecoderFallbackTest, SilentHardwareFallsBackToFfmpegOnce) {
  RegisterHw("h264", 0, 0);
  RegisterGoogleSw("h264");
  hwMode_ = FakeMode::Silent;
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(hwOpened_.load(), 1);
  EXPECT_EQ(swOpened_.load(), 0);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.h264");
  // The one midstream switch is spent.
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback());
  VideoRegistry::Instance().Release(e->id());
}

// Same, for a decoder whose input side reports an error.
TEST_F(DecoderFallbackTest, InputBufferFailureFallsBackToFfmpegOnce) {
  RegisterHw("h264", 0, 0);
  RegisterGoogleSw("h264");
  hwMode_ = FakeMode::InputBufferFail;
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(hwOpened_.load(), 1);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.h264");
  VideoRegistry::Instance().Release(e->id());
}

// VideoToolbox invalidates a decoder's session in the background. That is not a broken
// stream: the decoder is opened again and decoding goes on, without an error.
TEST_F(DecoderFallbackTest, LostSessionOpensTheDecoderAgain) {
  RegisterHw("h264", 0, 0);
  RegisterGoogleSw("h264");
  hwMode_ = FakeMode::SessionLostFirst;
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(hwOpened_.load(), 2);  // the lost session and the one opened again
  VideoRegistry::Instance().Release(e->id());
}

// A decoder that loses its session again at once is reported with a VIDEO_DECODE_*
// code, not the decoder's internal "invalid-session".
TEST_F(DecoderFallbackTest, LostSessionTwiceIsAClearDecodeError) {
  RegisterHw("h264", 0, 0);
  hwMode_ = FakeMode::SessionLostAlways;
  auto e = Open("h264_16x32.mp4", codec::Policy::Hardware);
  ASSERT_NE(e, nullptr);
  FrameRequest req;
  req.ptsUs = 0;
  auto lease = VideoFrameAccess::Acquire(e->id(), req);
  ASSERT_FALSE(lease.ok());
  EXPECT_EQ(lease.status.errorCode, kErrDecodeFailed);
  EXPECT_NE(lease.status.errorMessage.find("session was lost"), std::string::npos)
      << lease.status.errorMessage;
  EXPECT_EQ(hwOpened_.load(), 2);
  VideoRegistry::Instance().Release(e->id());
}

// A cause that is not a lost session does not drop the decoder.
TEST_F(DecoderFallbackTest, ReopenOnlyForALostSession) {
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  const Status failed = Status::Fail(kErrDecodeFailed, "input buffer");
  EXPECT_FALSE(e->TryReopenAfterSessionLoss(&failed));
  EXPECT_FALSE(e->TryReopenAfterSessionLoss(nullptr));
  const Status lost = Status::Fail(kDecoderSessionLostCode, "vt session");
  EXPECT_TRUE(e->TryReopenAfterSessionLoss(&lost));
  VideoRegistry::Instance().Release(e->id());
}

// A forced hardware policy never silently switches to FFmpeg.
TEST_F(DecoderFallbackTest, HardwareOnlyPolicyDoesNotFallBack) {
  RegisterHw("h264", 0, 0);
  hwMode_ = FakeMode::Silent;
  auto e = Open("h264_16x32.mp4", codec::Policy::Hardware);
  ASSERT_NE(e, nullptr);
  FrameRequest req;
  req.ptsUs = 0;
  auto lease = VideoFrameAccess::Acquire(e->id(), req);
  ASSERT_FALSE(lease.ok());
  // A decoder that took the packets and never produced a frame cannot decode
  // this stream: the code says so and the message names the decoder.
  EXPECT_EQ(lease.status.errorCode, kErrCodecUnsupported);
  EXPECT_NE(lease.status.errorMessage.find("mc.hw"), std::string::npos)
      << lease.status.errorMessage;
  EXPECT_NE(lease.status.errorMessage.find("cannot decode"), std::string::npos)
      << lease.status.errorMessage;
  VideoRegistry::Instance().Release(e->id());
}

// A cancel (or any non-decoder failure) must not spend the one fallback.
TEST_F(DecoderFallbackTest, NonDecoderFailureKeepsTheFallback) {
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  RegisterHw("h264", 0, 0);
  e->SetDecodePolicy(codec::Policy::PreferHardware);
  const Status cancelled = Status::Fail(kErrCancelled, "export");
  const Status range = Status::Fail(kErrFrameOutOfRange, "x");
  const Status budget = Status::Fail(kErrMemoryBudget, "x");
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback(&cancelled));
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback(&range));
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback(&budget));
  const Status failed = Status::Fail(kErrDecodeFailed, "input buffer");
  EXPECT_TRUE(e->TryMidstreamSoftwareFallback(&failed));
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback(&failed));
  VideoRegistry::Instance().Release(e->id());
}

// A software decode that fails must not burn the fallback on itself: FFmpeg
// is the last stop, the failure is reported as it is.
TEST_F(DecoderFallbackTest, FfmpegSessionDoesNotFallBackToItself) {
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  ASSERT_TRUE(e->StickySession());
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.h264");
  EXPECT_FALSE(e->TryMidstreamSoftwareFallback());
  VideoRegistry::Instance().Release(e->id());
}

// 10-bit stream: the 8-bit hardware path is skipped by capability, FFmpeg
// decodes it, and the frames come out as correct 8-bit NV12.
TEST_F(DecoderFallbackTest, Main10SkipsEightBitHardwareAndDecodesInFfmpeg) {
  RegisterHw("hevc", 0, 0);
  RegisterGoogleSw("hevc");
  auto e = Open("hevc_main10.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->packets()->track().bitDepth, 10);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.hevc");
  EXPECT_EQ(hwOpened_.load(), 0);
  EXPECT_EQ(swOpened_.load(), 0);
  VideoRegistry::Instance().Release(e->id());
}

// Main10 where the hardware row claims 10-bit but cannot decode: midstream
// fallback to FFmpeg, every frame delivered.
TEST_F(DecoderFallbackTest, Main10WithBrokenTenBitHardwareFallsBack) {
  RegisterHw("hevc", 0, 0);
  // Raise the row's bit depth the way a platform capability probe would.
  auto all = codec::CodecCatalog::Instance().All();
  for (auto& p : all) {
    if (p.name == "mc.hw") p.caps.maxBitDepth = 10;
  }
  codec::CodecCatalog::Instance().ReplaceAll(all);
  RegisterGoogleSw("hevc");
  hwMode_ = FakeMode::Silent;
  auto e = Open("hevc_main10.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(IterateAll(e, 15), 15);
  EXPECT_EQ(hwOpened_.load(), 1);
  EXPECT_EQ(e->lastDecoderDecision().provider, "ffmpeg.hevc");
  VideoRegistry::Instance().Release(e->id());
}

// 10-bit to 8-bit keeps limited range: luma and neutral chroma are right.
TEST_F(DecoderFallbackTest, Main10FramesConvertToCorrectEightBitValues) {
  auto e = Open("hevc_main10.mp4", codec::Policy::Software);
  ASSERT_NE(e, nullptr);
  for (int i : {0, 1, 7, 14}) {
    FrameRequest req;
    req.ptsUs = (static_cast<int64_t>(i) * 1000000 + 29) / 30;
    auto lease = VideoFrameAccess::Acquire(e->id(), req);
    ASSERT_TRUE(lease.ok()) << lease.status.errorMessage;
    EXPECT_NEAR(MeanLuma(lease.value.view()), ExpectedLuma(i), 2.5) << i;
    EXPECT_NEAR(MeanChroma(lease.value.view()), 128.0, 2.5) << i;
  }
  VideoRegistry::Instance().Release(e->id());
}

// The preview plans with the real track of the file: the 10-bit stream skips
// the 8-bit hardware and Google rows and lands on FFmpeg; the 16x32 stream
// below the hardware minimum puts FFmpeg ahead of the Google decoder.
TEST_F(DecoderFallbackTest, PreviewPlanMain10PicksFfmpeg) {
  RegisterHw("hevc", 0, 0);
  RegisterGoogleSw("hevc");
  auto e = Open("hevc_main10.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  auto req = preview::MakeDisplayRequest(
      e->packets()->track(), codec::Policy::PreferHardware, "vprev_test");
  EXPECT_EQ(req.stream.bitDepth, 10);
  auto plan = codec::MakePlan(req, codec::CodecCatalog::Instance());
  ASSERT_EQ(plan.steps.size(), 1u);
  EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.hevc");
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(DecoderFallbackTest, PreviewPlanTinyClipPicksFfmpegBeforeGoogle) {
  RegisterHw("h264", 64, 64);
  RegisterGoogleSw("h264");
  auto e = Open("h264_16x32.mp4", codec::Policy::PreferHardware);
  ASSERT_NE(e, nullptr);
  auto req = preview::MakeDisplayRequest(
      e->packets()->track(), codec::Policy::PreferHardware, "vprev_test");
  auto plan = codec::MakePlan(req, codec::CodecCatalog::Instance());
  ASSERT_EQ(plan.steps.size(), 2u);
  EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.h264");
  EXPECT_EQ(plan.steps[1].provider->name, "OMX.google.h264.decoder");
  VideoRegistry::Instance().Release(e->id());
}

#endif  // HAVE_FFMPEG

// Secure codecs need protected surfaces and DRM: registering the codec list of
// a phone must leave them out, so no decode / encode / display plan lists one.
TEST(SecureCodecRegistration, SecureCodecsNeverReachTheCatalogOrAPlan) {
  codec::CodecCatalog::Instance().Clear();
  const char* const names[] = {"c2.mtk.avc.decoder", "c2.mtk.avc.decoder.secure",
                               "OMX.MTK.VIDEO.DECODER.AVC.secure"};
  for (const char* n : names) {
    RegisterNamedVideoCodec(n, "h264", false, true, 0, 0, 4096, 4096, 2, 2, 0,
                            16, 16, 4, 0);
  }
  RegisterNamedVideoCodec("c2.mtk.avc.encoder.SECURE", "h264", true, true, 0, 0,
                          4096, 4096, 2, 2, 0, 16, 16, 4, 0);
  for (const auto& p : codec::CodecCatalog::Instance().All()) {
    EXPECT_EQ(p.name.find("secure"), std::string::npos) << p.name;
    EXPECT_EQ(p.name.find("SECURE"), std::string::npos) << p.name;
  }
  EXPECT_EQ(codec::CodecCatalog::Instance().All().size(), 1u);
  codec::Request req;
  req.media = codec::Media::Video;
  req.dir = codec::Direction::Decode;
  req.stream.codec = "h264";
  req.stream.width = 1280;
  req.stream.height = 720;
  req.policy = codec::Policy::PreferHardware;
  const auto plan = codec::MakePlan(req, codec::CodecCatalog::Instance());
  ASSERT_FALSE(plan.steps.empty());
  for (const auto& st : plan.steps) {
    EXPECT_EQ(st.provider->name.find("secure"), std::string::npos);
  }
  codec::CodecCatalog::Instance().Clear();
}

// The Google VP9 encoder writes no colour space into the bitstream; the bundled
// libvpx (FFmpeg) does. Software VP9 encode must plan the bundled encoder first
// and keep the Google one as the next candidate.
TEST(EncoderPlanOrder, BundledVp9BeforeGoogleSoftwareEncoder) {
  codec::CodecCatalog::Instance().Clear();
  RegisterNamedVideoCodec("c2.android.vp9.encoder", "vp9", true, false, 0, 0,
                          4096, 4096, 2, 2, 0, 16, 16, 4, 0);
  codec::Provider b;
  b.media = codec::Media::Video;
  b.dir = codec::Direction::Encode;
  b.codec = "vp9";
  b.tier = codec::Tier::Software;
  b.origin = codec::Origin::Bundled;
  b.name = "ffmpeg.vp9";
  b.caps.maxW = 7680;
  b.caps.maxH = 4320;
  codec::CodecCatalog::Instance().Register(b);
  codec::Request req;
  req.media = codec::Media::Video;
  req.dir = codec::Direction::Encode;
  req.stream.codec = "vp9";
  req.stream.width = 640;
  req.stream.height = 360;
  req.stream.fps = 30;
  for (auto policy : {codec::Policy::Software, codec::Policy::PreferHardware}) {
    req.policy = policy;
    const auto plan = codec::MakePlan(req, codec::CodecCatalog::Instance());
    ASSERT_EQ(plan.steps.size(), 2u);
    EXPECT_EQ(plan.steps[0].provider->name, "ffmpeg.vp9");
    EXPECT_EQ(plan.steps[1].provider->name, "c2.android.vp9.encoder");
  }
  codec::CodecCatalog::Instance().Clear();
}
