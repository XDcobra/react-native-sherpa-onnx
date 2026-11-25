// G4: the encoder input modes (buffers / Surface / pixel buffer pool), their
// choice per candidate before Configure, the fake's state machine and the
// bounded config wait the GPU output shares with the export.

#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "encode/EncoderConfigWait.h"
#include "encode/EncoderInputMode.h"
#include "encode/FakeEncoder.h"
#include "synth.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
namespace codec = sherpa_onnx::codec;

namespace {

EncoderInputQuery Android(int api, int bitDepth = 8) {
  EncoderInputQuery q;
  q.host = EncoderHost::Android;
  q.androidApi = api;
  q.platformEncoder = true;
  q.encoderName = "c2.vendor.hevc.encoder";
  q.codec = VideoCodec::Hevc;
  q.bitDepth = bitDepth;
  return q;
}

EncoderInputQuery Apple(VideoCodec codec, int bitDepth = 8) {
  EncoderInputQuery q;
  q.host = EncoderHost::Apple;
  q.platformEncoder = true;
  q.encoderName = "vt";
  q.codec = codec;
  q.bitDepth = bitDepth;
  return q;
}

RawFrame Nv12(int w, int h, int64_t pts) {
  static std::vector<uint8_t> buf;
  buf.assign(static_cast<size_t>(w * h * 3 / 2), 0x80);
  RawFrame f;
  f.ptsUs = pts;
  f.nv12.width = w;
  f.nv12.height = h;
  f.nv12.y = {buf.data(), w};
  f.nv12.uv = {buf.data() + w * h, w};
  return f;
}

}  // namespace

// --- ChooseEncoderInput ------------------------------------------------------

TEST(EncoderInputChoice, AndroidSurfaceFromApi26BuffersBelow) {
  for (int api : {24, 25}) {
    const auto c = ChooseEncoderInput(Android(api));
    ASSERT_TRUE(c.status.ok) << api;
    EXPECT_EQ(c.mode, EncoderInput::Buffers) << api;
    EXPECT_TRUE(c.readback) << api;
  }
  for (int api : {26, 28, 33, 36}) {
    const auto c = ChooseEncoderInput(Android(api));
    ASSERT_TRUE(c.status.ok) << api;
    EXPECT_EQ(c.mode, EncoderInput::Surface) << api;
    EXPECT_FALSE(c.readback) << api;
  }
}

TEST(EncoderInputChoice, AndroidTenBitNeedsMain10AndHdrEditing) {
  // The phone's case: lists Main only and has no FEATURE_HdrEditing.
  auto q = Android(36, 10);
  q.encoderMaxBitDepth = 8;
  auto c = ChooseEncoderInput(q);
  EXPECT_FALSE(c.status.ok);
  EXPECT_EQ(c.status.errorCode, kErrCodecUnsupported);
  EXPECT_NE(c.status.errorMessage.find("FEATURE_HdrEditing"), std::string::npos);
  EXPECT_NE(c.status.errorMessage.find("c2.vendor.hevc.encoder"), std::string::npos);

  // Main10 listed, but no FEATURE_HdrEditing: 10-bit only as P010 buffers.
  q.encoderMaxBitDepth = 10;
  c = ChooseEncoderInput(q);
  EXPECT_FALSE(c.status.ok);
  EXPECT_NE(c.status.errorMessage.find("FEATURE_HdrEditing"), std::string::npos);

  // The feature without a 10-bit profile.
  q.encoderMaxBitDepth = 8;
  q.hdrEditing = true;
  c = ChooseEncoderInput(q);
  EXPECT_FALSE(c.status.ok);
  EXPECT_NE(c.status.errorMessage.find("10-bit profile"), std::string::npos);

  // The feature below API 33 cannot be real; still refused.
  q.encoderMaxBitDepth = 10;
  q.androidApi = 32;
  EXPECT_FALSE(ChooseEncoderInput(q).status.ok);

  q.androidApi = 33;
  c = ChooseEncoderInput(q);
  ASSERT_TRUE(c.status.ok) << c.status.errorMessage;
  EXPECT_EQ(c.mode, EncoderInput::Surface);

  // No Surface at all below 26, so no 10-bit there.
  q.androidApi = 25;
  EXPECT_FALSE(ChooseEncoderInput(q).status.ok);

  // E25: FEATURE_HlgEditing (API 35) without FEATURE_HdrEditing takes HLG only.
  q.hdrEditing = false;
  q.hlgEditing = true;
  q.androidApi = 35;
  c = ChooseEncoderInput(q);
  EXPECT_FALSE(c.status.ok) << "PQ needs FEATURE_HdrEditing";
  q.hlgOutput = true;
  c = ChooseEncoderInput(q);
  ASSERT_TRUE(c.status.ok) << c.status.errorMessage;
  EXPECT_EQ(c.mode, EncoderInput::Surface);
  q.androidApi = 34;
  c = ChooseEncoderInput(q);
  EXPECT_FALSE(c.status.ok) << "FEATURE_HlgEditing is API 35";
  EXPECT_NE(c.status.errorMessage.find("FEATURE_HlgEditing"), std::string::npos);
}

TEST(EncoderInputChoice, ApplePoolAndTenBitHevcOnly) {
  auto c = ChooseEncoderInput(Apple(VideoCodec::H264));
  ASSERT_TRUE(c.status.ok);
  EXPECT_EQ(c.mode, EncoderInput::PixelBufferPool);
  EXPECT_FALSE(c.readback);
  c = ChooseEncoderInput(Apple(VideoCodec::Hevc, 10));
  ASSERT_TRUE(c.status.ok);
  EXPECT_EQ(c.mode, EncoderInput::PixelBufferPool);
  EXPECT_FALSE(ChooseEncoderInput(Apple(VideoCodec::H264, 10)).status.ok);
}

TEST(EncoderInputChoice, BundledEncodersReadBackEightBitOnly) {
  for (EncoderHost host : {EncoderHost::Android, EncoderHost::Apple, EncoderHost::Other}) {
    EncoderInputQuery q;
    q.host = host;
    q.androidApi = 36;
    q.platformEncoder = false;
    q.encoderName = "ffmpeg.vp9";
    q.codec = VideoCodec::Vp9;
    auto c = ChooseEncoderInput(q);
    ASSERT_TRUE(c.status.ok);
    EXPECT_EQ(c.mode, EncoderInput::Buffers);
    EXPECT_TRUE(c.readback);
    q.bitDepth = 10;
    EXPECT_FALSE(ChooseEncoderInput(q).status.ok);
  }
  auto q = Android(36);
  q.bitDepth = 12;
  EXPECT_FALSE(ChooseEncoderInput(q).status.ok);
}

TEST(EncoderInputChoice, QueryFromProviderCaps) {
  codec::Provider p;
  p.dir = codec::Direction::Encode;
  p.origin = codec::Origin::Platform;
  p.name = "c2.mtk.hevc.encoder";
  p.caps.maxBitDepthGpu = 10;
  p.caps.hdrEditing = true;
  auto q = EncoderInputQueryFor(p, VideoCodec::Hevc, 10);
  EXPECT_TRUE(q.platformEncoder);
  EXPECT_EQ(q.encoderMaxBitDepth, 10);
  EXPECT_TRUE(q.hdrEditing);
  p.origin = codec::Origin::Bundled;
  EXPECT_FALSE(EncoderInputQueryFor(p, VideoCodec::Hevc, 8).platformEncoder);
  p.origin = codec::Origin::Platform;
  p.name = "fake";
  EXPECT_FALSE(EncoderInputQueryFor(p, VideoCodec::Hevc, 8).platformEncoder);
}

// --- OpenEncoderForOutput ------------------------------------------------------

namespace {

/** Opens FakeEncoders and records the input mode each one had at Configure. */
struct RecordingOpener {
  std::map<std::string, FakeEncoder::Behaviour> behaviours;
  std::vector<std::string> opened;
  std::vector<EncoderInput> modesAtConfigure;

  struct Recording : FakeEncoder {
    RecordingOpener* owner = nullptr;
    Status Configure(const VideoTrackInfo& track, int bitrate) override {
      owner->modesAtConfigure.push_back(inputMode());
      return FakeEncoder::Configure(track, bitrate);
    }
  };

  EncoderOpener Fn() {
    return [this](const std::string& name) -> std::unique_ptr<EncoderBackend> {
      auto enc = std::make_unique<Recording>();
      enc->owner = this;
      auto it = behaviours.find(name);
      if (it != behaviours.end()) enc->SetBehaviourForTest(it->second);
      opened.push_back(name);
      return enc;
    };
  }
};

}  // namespace

TEST(EncoderOpenForOutput, SetsTheModeBeforeConfigure) {
  RecordingOpener opener;
  EncoderInputChoice chosen;
  VideoTrackInfo t = test::DefaultTrack();
  auto r = OpenEncoderForOutput("enc", Android(30), t, 2'000'000, &chosen, opener.Fn());
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  EXPECT_EQ(chosen.mode, EncoderInput::Surface);
  EXPECT_EQ(r.value->inputMode(), EncoderInput::Surface);
  EXPECT_NE(r.value->inputWindow(), nullptr);
  // After Configure the mode is fixed.
  EXPECT_FALSE(r.value->SetInputMode(EncoderInput::Buffers));
}

TEST(EncoderOpenForOutput, RefusedSurfaceFallsBackToReadbackForEightBit) {
  RecordingOpener opener;
  FakeEncoder::Behaviour b;
  b.acceptSurface = false;
  opener.behaviours["enc"] = b;
  EncoderInputChoice chosen;
  VideoTrackInfo t = test::DefaultTrack();
  auto r = OpenEncoderForOutput("enc", Android(30), t, 2'000'000, &chosen, opener.Fn());
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(chosen.mode, EncoderInput::Buffers);
  EXPECT_TRUE(chosen.readback);
  EXPECT_EQ(r.value->inputWindow(), nullptr);

  // 10-bit never falls back to 8-bit buffers.
  auto q = Android(33, 10);
  q.encoderMaxBitDepth = 10;
  q.hdrEditing = true;
  t.bitDepth = 10;
  auto r10 = OpenEncoderForOutput("enc", q, t, 2'000'000, &chosen, opener.Fn());
  EXPECT_FALSE(r10.ok());
  EXPECT_EQ(r10.status.errorCode, kErrCodecUnsupported);
}

TEST(EncoderOpenForOutput, RefusalOpensNothing) {
  RecordingOpener opener;
  auto q = Android(36, 10);
  EncoderInputChoice chosen;
  VideoTrackInfo t = test::DefaultTrack();
  t.bitDepth = 10;
  auto r = OpenEncoderForOutput("enc", q, t, 0, &chosen, opener.Fn());
  EXPECT_FALSE(r.ok());
  EXPECT_TRUE(opener.opened.empty());
  EXPECT_FALSE(chosen.status.ok);
}

// The selector configures every candidate it tries: each one is switched
// before its Configure, and a candidate whose Configure fails gives way to the
// next one, which is switched as well.
TEST(EncoderOpenForOutput, EverySelectorCandidateIsSwitched) {
  codec::CodecRuntime::Instance().ResetForTest();
  codec::CodecCaps::Instance().Init(2LL * 1024 * 1024 * 1024);
  for (const char* name : {"hw.first", "hw.second"}) {
    codec::Provider p;
    p.media = codec::Media::Video;
    p.dir = codec::Direction::Encode;
    p.codec = "hevc";
    p.tier = codec::Tier::Hardware;
    p.origin = codec::Origin::Platform;
    p.name = name;
    p.rank = 0;  // ties break by name: hw.first is tried first
    p.caps.maxW = 4096;
    p.caps.maxH = 4096;
    codec::CodecCatalog::Instance().Register(p);
  }
  RecordingOpener opener;
  FakeEncoder::Behaviour broken;
  broken.failConfigure = true;
  opener.behaviours["hw.first"] = broken;

  VideoTrackInfo t = test::DefaultTrack();
  t.codec = VideoCodec::Hevc;
  codec::Request req;
  req.media = codec::Media::Video;
  req.dir = codec::Direction::Encode;
  req.use = codec::Use::Export;
  req.stream.codec = "hevc";
  req.stream.width = t.codedWidth;
  req.stream.height = t.codedHeight;
  req.policy = codec::Policy::PreferHardware;
  req.ownerKey = "g4-test";
  auto selected = codec::Select<EncoderBackend>(
      req, codec::CodecArbiter::Instance(),
      [&](const codec::Provider& p) {
        codec::Result<std::unique_ptr<EncoderBackend>> out;
        auto q = EncoderInputQueryFor(p, t.codec, 8);
        q.host = EncoderHost::Android;
        q.androidApi = 30;
        EncoderInputChoice chosen;
        auto r = OpenEncoderForOutput(p.name, q, t, 2'000'000, &chosen, opener.Fn());
        if (!r.ok()) {
          out.status = codec::Status::Fail(r.status.errorCode.c_str(), r.status.errorMessage);
          return out;
        }
        out.value = std::move(r.value);
        return out;
      });
  ASSERT_TRUE(selected.ok());
  EXPECT_EQ(selected.decision.provider, "hw.second");
  ASSERT_EQ(opener.opened.size(), 2u);
  EXPECT_EQ(opener.opened[0], "hw.first");
  ASSERT_EQ(opener.modesAtConfigure.size(), 2u);
  EXPECT_EQ(opener.modesAtConfigure[0], EncoderInput::Surface);
  EXPECT_EQ(opener.modesAtConfigure[1], EncoderInput::Surface);
  EXPECT_EQ(selected.backend->inputMode(), EncoderInput::Surface);
  selected.backend->Close();
  codec::CodecRuntime::Instance().ResetForTest();
}

// --- The input state machine (FakeEncoder, as every backend implements it) -----

TEST(EncoderInputStateMachine, BuffersModeIsTodaysFake) {
  FakeEncoder enc;
  EXPECT_EQ(enc.inputMode(), EncoderInput::Buffers);
  VideoTrackInfo t = test::DefaultTrack();
  ASSERT_TRUE(enc.Configure(t, 0).ok);
  EXPECT_FALSE(enc.CodecConfig().empty());
  EXPECT_EQ(enc.inputWindow(), nullptr);
  EXPECT_EQ(enc.pixelBufferPool(), nullptr);
  std::vector<EncodedPacket> out;
  ASSERT_TRUE(enc.Encode(Nv12(t.codedWidth, t.codedHeight, 0), &out).ok);
  EXPECT_EQ(out.size(), 1u);
  EXPECT_FALSE(enc.EncodePixelBuffer(&out, 0, &out).ok);
  EXPECT_FALSE(enc.PresentForTest(0).ok);
}

TEST(EncoderInputStateMachine, SurfaceModeLifecycle) {
  FakeEncoder enc;
  FakeEncoder::Behaviour b;
  b.outputLag = 2;
  b.configAfterFrames = 3;
  enc.SetBehaviourForTest(b);
  ASSERT_TRUE(enc.SetInputMode(EncoderInput::Surface));
  EXPECT_EQ(enc.inputWindow(), nullptr);  // no window before Configure
  VideoTrackInfo t = test::DefaultTrack();
  ASSERT_TRUE(enc.Configure(t, 0).ok);
  ASSERT_NE(enc.inputWindow(), nullptr);
  EXPECT_FALSE(enc.SetInputMode(EncoderInput::Buffers));
  std::vector<EncodedPacket> out;
  EXPECT_FALSE(enc.Encode(Nv12(t.codedWidth, t.codedHeight, 0), &out).ok);

  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(enc.PresentForTest(i * 1000).ok);
    ASSERT_TRUE(enc.DrainAvailable(&out).ok);
    EXPECT_EQ(enc.CodecConfig().empty(), i < 2) << i;
  }
  // Two frames held by the codec's pipeline.
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0].ptsUs, 0);
  EXPECT_EQ(out[1].ptsUs, 1000);
  ASSERT_TRUE(enc.Flush(&out).ok);
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(out[3].ptsUs, 3000);
  EXPECT_FALSE(enc.PresentForTest(5000).ok);  // after end of stream
  enc.Close();
  EXPECT_EQ(enc.inputWindow(), nullptr);
  // The mode stays across Close; a new Configure gets a new window.
  EXPECT_EQ(enc.inputMode(), EncoderInput::Surface);
  ASSERT_TRUE(enc.Configure(t, 0).ok);
  EXPECT_NE(enc.inputWindow(), nullptr);
}

TEST(EncoderInputStateMachine, PoolModeTakesBuffersInOrder) {
  FakeEncoder enc;
  ASSERT_TRUE(enc.SetInputMode(EncoderInput::PixelBufferPool));
  VideoTrackInfo t = test::DefaultTrack();
  ASSERT_TRUE(enc.Configure(t, 0).ok);
  ASSERT_NE(enc.pixelBufferPool(), nullptr);
  int a = 0, b = 0;
  std::vector<EncodedPacket> out;
  ASSERT_TRUE(enc.EncodePixelBuffer(&a, 0, &out).ok);
  ASSERT_TRUE(enc.EncodePixelBuffer(&b, 1000, &out).ok);
  EXPECT_FALSE(enc.EncodePixelBuffer(nullptr, 2000, &out).ok);
  ASSERT_EQ(enc.pixelBuffersForTest().size(), 2u);
  EXPECT_EQ(enc.pixelBuffersForTest()[0], &a);
  EXPECT_EQ(enc.pixelBuffersForTest()[1], &b);
  EXPECT_EQ(out.size(), 2u);
}

TEST(EncoderInputStateMachine, DefaultBackendTakesOnlyBuffers) {
  struct Minimal : EncoderBackend {
    Status Configure(const VideoTrackInfo&, int) override { return Status::Ok(); }
    Status Encode(const RawFrame&, std::vector<EncodedPacket>*) override { return Status::Ok(); }
    Status Flush(std::vector<EncodedPacket>*) override { return Status::Ok(); }
    void Close() override {}
  } m;
  EXPECT_TRUE(m.SetInputMode(EncoderInput::Buffers));
  EXPECT_FALSE(m.SetInputMode(EncoderInput::Surface));
  EXPECT_FALSE(m.SetInputMode(EncoderInput::PixelBufferPool));
  EXPECT_EQ(m.inputWindow(), nullptr);
  EXPECT_EQ(m.pixelBufferPool(), nullptr);
  std::vector<EncodedPacket> out;
  EXPECT_FALSE(m.EncodePixelBuffer(&out, 0, &out).ok);
  EXPECT_TRUE(m.DrainAvailable(&out).ok);
}

// --- PrimeEncoderConfig ----------------------------------------------------------

namespace {

struct ConfigRun {
  Status status;
  int primed = 0;
  bool flushed = false;
  bool framesDone = false;
  size_t pending = 0;
  int framesIn = 0;
};

ConfigRun RunConfigWait(FakeEncoder::Behaviour b, int clipFrames,
                        const ConfigWaitLimits& limits = {}) {
  FakeEncoder enc;
  enc.SetBehaviourForTest(b);
  EXPECT_TRUE(enc.SetInputMode(EncoderInput::Surface));
  EXPECT_TRUE(enc.Configure(test::DefaultTrack(), 0).ok);
  ConfigRun run;
  int next = 0;
  std::vector<EncodedPacket> pending;
  run.status = PrimeEncoderConfig(
      [&] { return !enc.CodecConfig().empty(); },
      [&](std::vector<EncodedPacket>* out, bool* done) {
        if (next >= clipFrames) {
          *done = true;
          return Status::Ok();
        }
        Status st = enc.PresentForTest(next++ * 33333);
        if (!st.ok) return st;
        return enc.DrainAvailable(out);
      },
      [&](std::vector<EncodedPacket>* out) { return enc.Flush(out); }, &pending,
      &run.framesDone, &run.flushed, &run.primed, limits);
  run.pending = pending.size();
  run.framesIn = next;
  return run;
}

}  // namespace

TEST(EncoderConfigWait, ConfigAfterSomePresentedFrames) {
  FakeEncoder::Behaviour b;
  b.configAfterFrames = 5;  // G0: 2-8 swaps on Surface input
  b.outputLag = 2;
  const auto run = RunConfigWait(b, 300);
  ASSERT_TRUE(run.status.ok) << run.status.errorMessage;
  EXPECT_EQ(run.primed, 5);
  EXPECT_FALSE(run.flushed);
  EXPECT_FALSE(run.framesDone);
  EXPECT_EQ(run.pending, 3u);  // 5 in, 2 held back by the codec
}

TEST(EncoderConfigWait, ShortClipsGetTheirConfigByFlush) {
  for (int frames : {1, 2, 3}) {
    FakeEncoder::Behaviour b;
    b.configAfterFrames = -1;  // only after end of input
    b.outputLag = 4;
    const auto run = RunConfigWait(b, frames);
    ASSERT_TRUE(run.status.ok) << frames;
    EXPECT_TRUE(run.flushed) << frames;
    EXPECT_TRUE(run.framesDone) << frames;
    EXPECT_EQ(run.pending, static_cast<size_t>(frames)) << frames;
  }
}

TEST(EncoderConfigWait, BoundedByFramesAndBytes) {
  FakeEncoder::Behaviour b;
  b.configAfterFrames = 1000;
  ConfigWaitLimits limits;
  limits.maxFrames = 60;
  auto run = RunConfigWait(b, 300, limits);
  EXPECT_FALSE(run.status.ok);
  EXPECT_EQ(run.status.errorCode, kErrEncodeFailed);
  EXPECT_EQ(run.framesIn, 60);
  limits.maxFrames = 1000;
  limits.maxBytes = 20;  // 5 bytes per fake packet
  run = RunConfigWait(b, 300, limits);
  EXPECT_FALSE(run.status.ok);
  EXPECT_LT(run.framesIn, 10);
}

// --- The 10-bit check on the parameter sets ---------------------------------------------

#include "encode/CodecConfigProfile.h"

TEST(EncoderConfigProfile, ReadsAnnexBAndHvcc) {
  // Parameter sets of the MediaTek HEVC encoder (G4 phone probe): asked for
  // Main10, P010 input wrote general_profile_idc 2, NV12 input 1.
  const std::vector<uint8_t> vps = {0, 0, 0, 1, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01};
  std::vector<uint8_t> main10 = vps;
  for (uint8_t b : {0, 0, 0, 1, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00}) main10.push_back(b);
  std::vector<uint8_t> main8 = vps;
  for (uint8_t b : {0, 0, 0, 1, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00}) main8.push_back(b);
  EXPECT_EQ(HevcProfileIdcFromConfig(main10), 2);
  EXPECT_TRUE(HevcConfigIsTenBit(main10));
  EXPECT_EQ(HevcProfileIdcFromConfig(main8), 1);
  EXPECT_FALSE(HevcConfigIsTenBit(main8));
  std::vector<uint8_t> hvcc(23, 0);
  hvcc[0] = 1;
  hvcc[1] = 0x02;
  EXPECT_EQ(HevcProfileIdcFromConfig(hvcc), 2);
  EXPECT_EQ(HevcProfileIdcFromConfig({}), -1);
  EXPECT_EQ(HevcProfileIdcFromConfig(vps), -1);
}

// --- The catalog carries what the 10-bit rule needs ---------------------------------------

#include "decode/DecoderBackend.h"

TEST(EncoderInputCatalog, EncoderProfilesAndHdrEditingReachTheProvider) {
  // HEVCProfileMain = 1, HEVCProfileMain10 = 2.
  RegisterNamedVideoCodec("c2.vendor.hevc.encoder", "hevc", true, true, 128, 128, 4096, 4096, 2,
                          2, 0, 16, 16, 4, 0, {1, 2}, true);
  RegisterNamedVideoCodec("c2.mtk.hevc.encoder", "hevc", true, true, 160, 128, 3840, 2176, 2, 2,
                          0, 16, 16, 10, 0, {1}, false);
  // A decoder never claims the encoder-only feature.
  RegisterNamedVideoCodec("c2.vendor.hevc.decoder", "hevc", false, true, 64, 64, 4096, 4096, 2,
                          2, 0, 16, 16, 4, 0, {1, 2}, true);
  const codec::Provider* vendor = nullptr;
  const codec::Provider* mtk = nullptr;
  const codec::Provider* dec = nullptr;
  const auto all = codec::CodecCatalog::Instance().All();
  for (const auto& p : all) {
    if (p.name == "c2.vendor.hevc.encoder") vendor = &p;
    if (p.name == "c2.mtk.hevc.encoder") mtk = &p;
    if (p.name == "c2.vendor.hevc.decoder") dec = &p;
  }
  ASSERT_TRUE(vendor && mtk && dec);
  EXPECT_EQ(vendor->caps.maxBitDepthGpu, 10);
  EXPECT_TRUE(vendor->caps.hdrEditing);
  EXPECT_EQ(mtk->caps.maxBitDepthGpu, 8);
  EXPECT_FALSE(mtk->caps.hdrEditing);
  EXPECT_FALSE(dec->caps.hdrEditing);
  EXPECT_EQ(dec->caps.maxBitDepthGpu, 10);
  // Today's encoder rule is unchanged: the CPU depth stays 8.
  EXPECT_EQ(vendor->caps.maxBitDepth, 8);

  auto q = EncoderInputQueryFor(*vendor, VideoCodec::Hevc, 10);
  q.host = EncoderHost::Android;
  q.androidApi = 33;
  EXPECT_TRUE(ChooseEncoderInput(q).status.ok);
  q = EncoderInputQueryFor(*mtk, VideoCodec::Hevc, 10);
  q.host = EncoderHost::Android;
  q.androidApi = 36;
  EXPECT_FALSE(ChooseEncoderInput(q).status.ok);
}

// G5: an encoder whose Surface colour probe is untrusted (failed, not affine,
// clamping or bending) gets NV12 buffers by readback, converted by our own
// matrix, instead of RGB that it converts its own way.
TEST(EncoderInputChoice, UntrustedSurfaceProbeTakesReadback) {
  EncoderInputQuery q;
  q.host = EncoderHost::Android;
  q.androidApi = 33;
  q.platformEncoder = true;
  q.encoderName = "c2.vendor.avc.encoder";
  q.codec = VideoCodec::H264;
  q.bitDepth = 8;
  EXPECT_EQ(ChooseEncoderInput(q).mode, EncoderInput::Surface);
  q.surfaceUntrusted = true;
  const EncoderInputChoice c = ChooseEncoderInput(q);
  ASSERT_TRUE(c.status.ok);
  EXPECT_EQ(c.mode, EncoderInput::Buffers);
  EXPECT_TRUE(c.readback);
  // Below API 26 it is buffers anyway; Apple pools are not probed.
  q.androidApi = 25;
  EXPECT_EQ(ChooseEncoderInput(q).mode, EncoderInput::Buffers);
  q.host = EncoderHost::Apple;
  EXPECT_EQ(ChooseEncoderInput(q).mode, EncoderInput::PixelBufferPool);
}

// G6: a platform software encoder converts the RGBA of its input Surface on
// the CPU (A03, c2.android.avc.encoder, 1080p: 17.9 fps by Surface, 30.8 fps
// by readback), so 8-bit output takes NV12 buffers by readback; a hardware
// encoder keeps its Surface (OMX.sprd.h264.encoder: 36.4 vs 28.8 fps).
TEST(EncoderInputChoice, SoftwarePlatformEncoderTakesReadback) {
  EncoderInputQuery q;
  q.host = EncoderHost::Android;
  q.androidApi = 33;
  q.platformEncoder = true;
  q.encoderName = "c2.android.avc.encoder";
  q.codec = VideoCodec::H264;
  q.bitDepth = 8;
  q.softwareEncoder = true;
  const EncoderInputChoice c = ChooseEncoderInput(q);
  ASSERT_TRUE(c.status.ok);
  EXPECT_EQ(c.mode, EncoderInput::Buffers);
  EXPECT_TRUE(c.readback);
  q.softwareEncoder = false;
  q.encoderName = "OMX.sprd.h264.encoder";
  EXPECT_EQ(ChooseEncoderInput(q).mode, EncoderInput::Surface);

  // The query carries the catalog's tier.
  codec::Provider p;
  p.dir = codec::Direction::Encode;
  p.origin = codec::Origin::Platform;
  p.name = "c2.android.avc.encoder";
  p.tier = codec::Tier::Software;
  EXPECT_TRUE(EncoderInputQueryFor(p, VideoCodec::H264, 8).softwareEncoder);
  p.tier = codec::Tier::Hardware;
  p.name = "OMX.sprd.h264.encoder";
  EXPECT_FALSE(EncoderInputQueryFor(p, VideoCodec::H264, 8).softwareEncoder);
}
