// G4 host tests: the encode pipeline (ordering, fences, leases, slots), the
// readback ring, stills and the Surface encoder's colour probe maths. All
// against the recording fake device and the fake encoder: no GPU, no codec.

#include <gtest/gtest.h>

#include <cmath>
#include <memory>
#include <vector>

#include "compose/ColorMath.h"
#include "compose/EncodePipeline.h"
#include "compose/EncoderColour.h"
#include "compose/ReadbackSink.h"
#include "compose/ShaderUniforms.h"
#include "compose/ProbeCache.h"
#include "compose/StillReadback.h"
#include "encode/EncoderConfigWait.h"
#include "encode/FakeEncoder.h"
#include "fake_gpu_device.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using sherpa_onnx::video::compose::test::FakeGpuDevice;

namespace {

constexpr int kW = 64;
constexpr int kH = 48;

Scene SolidScene(int64_t pts, double grey = 0.5) {
  Scene s;
  s.outPtsUs = pts;
  s.canvas.width = kW;
  s.canvas.height = kH;
  s.canvas.background.color = {grey, grey, grey, 1};
  return s;
}

VideoTrackInfo Track() {
  VideoTrackInfo t;
  t.codec = VideoCodec::H264;
  t.codedWidth = kW;
  t.codedHeight = kH;
  t.nominalFps = {30, 1};
  return t;
}

const FrameLookup kNoFrames = [](const Draw&) -> const FrameBinding* { return nullptr; };

struct Rig {
  FakeGpuDevice dev;
  Renderer renderer{&dev};
  FakeEncoder enc;
  OutputColor out;
  std::unique_ptr<ReadbackSink> sink;
  std::unique_ptr<EncodePipeline> pipe;

  explicit Rig(int slots, PipelineOptions o = {}) {
    EXPECT_TRUE(enc.Configure(Track(), 0).ok);
    sink = std::make_unique<ReadbackSink>(&enc, out, kW, kH, slots);
    pipe = std::make_unique<EncodePipeline>(&renderer, sink.get(), o);
    EXPECT_TRUE(pipe->Begin(kW, kH, TextureFormat::Rgba8).ok);
  }
};

std::vector<int64_t> Pts(const std::vector<EncodedPacket>& pkts) {
  std::vector<int64_t> v;
  for (const auto& p : pkts) v.push_back(p.ptsUs);
  return v;
}

}  // namespace

// --- Pipeline + readback ring ------------------------------------------------------

TEST(ComposeEncodePipeline, ReadbackRingNeverEncodesBeforeItsFence) {
  Rig rig(3);
  std::vector<EncodedPacket> out;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(rig.pipe->Push(SolidScene(i * 1000), kNoFrames, {}, i * 1000, &out).ok);
  }
  // Three frames recorded and submitted, none of their fences complete.
  EXPECT_EQ(rig.sink->inFlight(), 3);
  EXPECT_EQ(rig.enc.encodeCount(), 0);
  EXPECT_EQ(rig.dev.waits, 0);
  EXPECT_EQ(rig.dev.pendingReadbacks(), 6u);  // Y + CbCr per frame

  // The fourth frame needs a slot: it waits for the oldest fence only.
  ASSERT_TRUE(rig.pipe->Push(SolidScene(3000), kNoFrames, {}, 3000, &out).ok);
  EXPECT_EQ(rig.dev.waits, 1);
  EXPECT_EQ(rig.enc.encodeCount(), 1);
  EXPECT_EQ(rig.pipe->stats().slotWaits, 1);

  // The GPU catches up: Poll hands the rest over without waiting.
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(rig.pipe->Poll(&out).ok);
  EXPECT_EQ(rig.enc.encodeCount(), 4);
  EXPECT_EQ(rig.dev.waits, 1);
  ASSERT_TRUE(rig.pipe->Push(SolidScene(4000), kNoFrames, {}, 4000, &out).ok);
  ASSERT_TRUE(rig.pipe->Finish(&out).ok);
  EXPECT_EQ(rig.enc.flushCount(), 1);
  EXPECT_EQ(Pts(out), (std::vector<int64_t>{0, 1000, 2000, 3000, 4000}));
  EXPECT_EQ(rig.dev.pendingReadbacks(), 0u);
  EXPECT_TRUE(rig.dev.errors.empty()) << rig.dev.errors.front();
}

TEST(ComposeEncodePipeline, RingReusesItsTargets) {
  Rig rig(2);
  std::vector<EncodedPacket> out;
  ASSERT_TRUE(rig.pipe->Push(SolidScene(0), kNoFrames, {}, 0, &out).ok);
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(rig.pipe->Push(SolidScene(1), kNoFrames, {}, 1, &out).ok);
  const size_t live = rig.dev.liveTextures();  // canvas + 2 slots x (Y, CbCr)
  EXPECT_EQ(live, 5u);
  for (int i = 2; i < 40; ++i) {
    rig.dev.CompleteUpTo(rig.dev.submitted());
    ASSERT_TRUE(rig.pipe->Push(SolidScene(i), kNoFrames, {}, i, &out).ok);
  }
  EXPECT_EQ(rig.dev.liveTextures(), live);
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(rig.pipe->Finish(&out).ok);
  EXPECT_EQ(out.size(), 40u);
}

TEST(ComposeEncodePipeline, ReadbackPlanesReachTheEncoderAsNv12) {
  // The fake reads back the clear colour's bytes: Y comes from the R8 target,
  // CbCr pairs from the RG8 one, at the NV12 strides.
  Rig rig(2);
  struct Spy : FakeEncoder {
    std::vector<uint8_t> y0, uv0;
    Status Encode(const RawFrame& f, std::vector<EncodedPacket>* out) override {
      y0.assign(f.nv12.y.data, f.nv12.y.data + f.nv12.width);
      uv0.assign(f.nv12.uv.data, f.nv12.uv.data + f.nv12.width);
      EXPECT_EQ(f.nv12.y.stride, kW);
      EXPECT_EQ(f.nv12.uv.stride, kW);
      return FakeEncoder::Encode(f, out);
    }
  } spy;
  ASSERT_TRUE(spy.Configure(Track(), 0).ok);
  ReadbackSink sink(&spy, OutputColor{}, kW, kH, 2);
  EncodePipeline pipe(&rig.renderer, &sink);
  ASSERT_TRUE(pipe.Begin(kW, kH, TextureFormat::Rgba8).ok);
  std::vector<EncodedPacket> out;
  ASSERT_TRUE(pipe.Push(SolidScene(0), kNoFrames, {}, 0, &out).ok);
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(pipe.Finish(&out).ok);
  ASSERT_EQ(spy.y0.size(), static_cast<size_t>(kW));
  // The fake never runs shaders; the planes are its R8 / RG8 bytes of the target's clear (none: 0).
  EXPECT_EQ(spy.uv0.size(), static_cast<size_t>(kW));
}

TEST(ComposeEncodePipeline, LeasesLiveUntilTheirFence) {
  Rig rig(3);
  std::vector<EncodedPacket> out;
  auto lease = std::make_shared<int>(7);
  std::weak_ptr<int> watch = lease;
  ASSERT_TRUE(rig.pipe->Push(SolidScene(0), kNoFrames, {lease}, 0, &out).ok);
  lease.reset();
  EXPECT_FALSE(watch.expired()) << "released while the GPU may still sample it";
  EXPECT_EQ(rig.pipe->heldLeases(), 1u);
  ASSERT_TRUE(rig.pipe->Poll(&out).ok);
  EXPECT_FALSE(watch.expired());
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(rig.pipe->Poll(&out).ok);
  EXPECT_TRUE(watch.expired());
  ASSERT_TRUE(rig.pipe->Finish(&out).ok);
}

TEST(ComposeEncodePipeline, SerialModeWaitsForEveryFrame) {
  PipelineOptions o;
  o.serial = true;
  Rig rig(3, o);
  std::vector<EncodedPacket> out;
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(rig.pipe->Push(SolidScene(i), kNoFrames, {}, i, &out).ok);
    EXPECT_EQ(rig.sink->inFlight(), 0);
    EXPECT_EQ(rig.enc.encodeCount(), i + 1);
  }
  EXPECT_GE(rig.dev.waits, 4);
  EXPECT_EQ(rig.pipe->stats().maxInFlight, 1);
  ASSERT_TRUE(rig.pipe->Finish(&out).ok);
}

TEST(ComposeEncodePipeline, PipelinedModeOverlapsUpToTheDepth) {
  Rig rig(3);
  std::vector<EncodedPacket> out;
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(rig.pipe->Push(SolidScene(i), kNoFrames, {}, i, &out).ok);
  }
  EXPECT_EQ(rig.pipe->stats().maxInFlight, 3);
  rig.dev.CompleteUpTo(rig.dev.submitted());
  ASSERT_TRUE(rig.pipe->Finish(&out).ok);
  EXPECT_EQ(out.size(), 10u);
}

TEST(ComposeEncodePipeline, FailsWhenNotBegunOrRenderFails) {
  FakeGpuDevice dev;
  Renderer renderer(&dev);
  FakeEncoder enc;
  ASSERT_TRUE(enc.Configure(Track(), 0).ok);
  ReadbackSink sink(&enc, OutputColor{}, kW, kH, 2);
  EncodePipeline pipe(&renderer, &sink);
  std::vector<EncodedPacket> out;
  EXPECT_FALSE(pipe.Push(SolidScene(0), kNoFrames, {}, 0, &out).ok);
  ASSERT_TRUE(pipe.Begin(kW, kH, TextureFormat::Rgba8).ok);
  Scene video = SolidScene(0);
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.width = kW;
  d.source.height = kH;
  video.draws.push_back(d);
  EXPECT_FALSE(pipe.Push(video, kNoFrames, {}, 0, &out).ok);  // no frame bound
  EXPECT_EQ(sink.inFlight(), 0);
  OutputColor ten;
  ten.bitDepth = 10;
  ReadbackSink tenBit(&enc, ten, kW, kH, 2);
  EXPECT_FALSE(tenBit.Record(renderer, pipe.canvas(), 0).ok);
}

// Surface input through the pipeline: frames reach the codec in order, the
// config comes after a few presented frames (G0), the shared config wait
// holds the packets back, and the stream is frame-exact.
TEST(ComposeEncodePipeline, SurfaceSinkWithTheConfigWait) {
  class FakeSurfaceSink final : public OutputSink {
   public:
    explicit FakeSurfaceSink(FakeEncoder* enc) : enc_(enc) {}
    int depth() const override { return 1; }
    int inFlight() const override { return recorded_ ? 1 : 0; }
    Status Record(Renderer& r, const TargetTexture& canvas, int64_t pts) override {
      if (!window_.target) {
        auto t = r.CreateTarget(canvas.width, canvas.height, TextureFormat::Rgba8);
        if (!t.ok()) return t.status;
        window_ = t.value;
      }
      recorded_ = true;
      pts_ = pts;
      return r.ToOutputRgba(canvas, Identity3(), window_);
    }
    Status Submitted(FenceValue, std::vector<EncodedPacket>* out) override {
      // A real sink swaps here (eglPresentationTimeANDROID + eglSwapBuffers).
      recorded_ = false;
      Status st = enc_->PresentForTest(pts_);
      if (!st.ok) return st;
      return enc_->DrainAvailable(out);
    }
    Status Pump(int64_t, std::vector<EncodedPacket>* out) override {
      return enc_->DrainAvailable(out);
    }
    Status Finish(std::vector<EncodedPacket>* out) override { return enc_->Flush(out); }

   private:
    FakeEncoder* enc_;
    TargetTexture window_;
    bool recorded_ = false;
    int64_t pts_ = 0;
  };
  for (int frames : {1, 2, 3, 10, 120}) {
    FakeGpuDevice dev;
    Renderer renderer(&dev);
    FakeEncoder enc;
    FakeEncoder::Behaviour b;
    b.configAfterFrames = frames <= 3 ? -1 : 5;
    b.outputLag = 3;
    enc.SetBehaviourForTest(b);
    ASSERT_TRUE(enc.SetInputMode(EncoderInput::Surface));
    ASSERT_TRUE(enc.Configure(Track(), 0).ok);
    FakeSurfaceSink sink(&enc);
    EncodePipeline pipe(&renderer, &sink);
    ASSERT_TRUE(pipe.Begin(kW, kH, TextureFormat::Rgba8).ok);
    int next = 0;
    std::vector<EncodedPacket> pending;
    bool done = false, flushed = false;
    int primed = 0;
    auto push = [&](std::vector<EncodedPacket>* out, bool* d) {
      if (next >= frames) {
        *d = true;
        return Status::Ok();
      }
      const int64_t pts = next * 33333;
      ++next;
      return pipe.Push(SolidScene(pts), kNoFrames, {}, pts, out);
    };
    ASSERT_TRUE(PrimeEncoderConfig([&] { return !enc.CodecConfig().empty(); }, push,
                                   [&](std::vector<EncodedPacket>* out) { return pipe.Finish(out); },
                                   &pending, &done, &flushed, &primed)
                    .ok)
        << frames;
    EXPECT_EQ(flushed, frames <= 3) << frames;
    std::vector<EncodedPacket> all = pending;
    while (!done) {
      ASSERT_TRUE(push(&all, &done).ok);
    }
    if (!flushed) {
      ASSERT_TRUE(pipe.Finish(&all).ok);
    }
    ASSERT_EQ(all.size(), static_cast<size_t>(frames)) << frames;
    for (int i = 0; i < frames; ++i) EXPECT_EQ(all[i].ptsUs, i * 33333) << frames;
  }
}

// --- Stills ----------------------------------------------------------------------

TEST(ComposeStillReadback, AsynchronousAtTheTargetSize) {
  FakeGpuDevice dev;
  Renderer renderer(&dev);
  StillReadback stills(&renderer);
  Scene a = SolidScene(0, 1.0);
  a.canvas.width = 32;
  a.canvas.height = 18;  // a thumbnail: rendered at its own size
  Scene b = SolidScene(0, 0.0);
  auto lease = std::make_shared<int>(1);
  std::weak_ptr<int> watch = lease;
  auto ta = stills.Request(a, kNoFrames, {lease});
  auto tb = stills.Request(b, kNoFrames, {});
  lease.reset();
  ASSERT_TRUE(ta.ok() && tb.ok());
  EXPECT_EQ(dev.waits, 0) << "Request must not wait";
  EXPECT_EQ(stills.pending(), 2u);
  EXPECT_FALSE(stills.Ready(ta.value));
  std::vector<uint8_t> px(32 * 18 * 4, 0);
  Status early = stills.Read(ta.value, px.data(), 32 * 4);
  EXPECT_EQ(early.errorCode, kErrTryAgain);
  EXPECT_FALSE(watch.expired());
  dev.CompleteUpTo(1);  // only the first still's submission
  EXPECT_TRUE(stills.Ready(ta.value));
  EXPECT_FALSE(stills.Ready(tb.value));
  ASSERT_TRUE(stills.Read(ta.value, px.data(), 32 * 4).ok);
  EXPECT_EQ(px[0], 255);
  EXPECT_EQ(px[(18 * 32 - 1) * 4 + 2], 255);
  EXPECT_TRUE(watch.expired());
  EXPECT_EQ(stills.Read(tb.value, px.data(), 32 * 4).errorCode, kErrTryAgain);
  dev.CompleteUpTo(2);
  px.assign(kW * kH * 4, 9);
  ASSERT_TRUE(stills.Read(tb.value, px.data(), kW * 4).ok);
  EXPECT_EQ(px[0], 0);
  EXPECT_EQ(stills.pending(), 0u);
  EXPECT_FALSE(stills.Read(tb.value, px.data(), kW * 4).ok);  // freed
  EXPECT_EQ(dev.waits, 0);
}

// A submission the GPU refused (Metal in the background) completes without
// running: its readback holds no picture, so the still fails instead of
// returning an empty image as a success.
TEST(ComposeStillReadback, AStillTheGpuRefusedFails) {
  struct Refusing : FakeGpuDevice {
    bool SubmissionFailed(FenceValue) override { return true; }
  };
  Refusing dev;
  Renderer renderer(&dev);
  StillReadback stills(&renderer);
  Scene a = SolidScene(0, 1.0);
  auto ta = stills.Request(a, kNoFrames, {});
  ASSERT_TRUE(ta.ok());
  dev.CompleteUpTo(1);
  ASSERT_TRUE(stills.Ready(ta.value));
  std::vector<uint8_t> px(kW * kH * 4, 0);
  const Status st = stills.Read(ta.value, px.data(), kW * 4);
  EXPECT_FALSE(st.ok) << "an empty picture came back as a still";
  EXPECT_EQ(st.errorCode, kErrGpuUnavailable);
  EXPECT_EQ(stills.pending(), 0u) << "the refused still is released";
}

// A GPU that never finishes the still ends the wait with a code JS can name, not
// the internal retry code.
TEST(ComposeStillReadback, AStillTheGpuNeverFinishesFailsWithAGpuCode) {
  FakeGpuDevice dev;
  Renderer renderer(&dev);
  StillReadback stills(&renderer);
  Scene a = SolidScene(0, 1.0);
  auto ta = stills.Request(a, kNoFrames, {});
  ASSERT_TRUE(ta.ok());
  std::vector<uint8_t> px(kW * kH * 4, 0);
  const Status st = stills.ReadWait(ta.value, px.data(), kW * 4, 30.0, 200);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrGpuUnavailable);
  EXPECT_NE(st.errorMessage.find("30 ms"), std::string::npos) << st.errorMessage;
  // Done in time it reads like Read.
  dev.CompleteUpTo(1);
  ASSERT_TRUE(stills.ReadWait(ta.value, px.data(), kW * 4, 30.0, 200).ok);
  EXPECT_EQ(px[0], 255);
}

// --- The probe cache ---------------------------------------------------------

namespace {
struct FakeProbeClock {
  std::chrono::steady_clock::time_point now = std::chrono::steady_clock::time_point{};
};
}  // namespace

TEST(ComposeProbeCache, AFailedProbeIsRetriedAndASuccessIsKept) {
  FakeProbeClock clk;
  ProbeCache<int> cache(std::chrono::seconds(30), [&clk] { return clk.now; });
  int runs = 0;
  auto failed = [](int v) { return v < 0; };
  // The first probe fails (a one-off); within the window it is not asked again.
  EXPECT_EQ(cache.GetOrRun("k", [&] { ++runs; return -1; }, failed), -1);
  EXPECT_EQ(cache.GetOrRun("k", [&] { ++runs; return 7; }, failed), -1);
  EXPECT_EQ(runs, 1);
  // After the window the probe runs again and its success is the answer for good.
  clk.now += std::chrono::seconds(31);
  EXPECT_EQ(cache.GetOrRun("k", [&] { ++runs; return 7; }, failed), 7);
  EXPECT_EQ(runs, 2);
  clk.now += std::chrono::hours(100);
  EXPECT_EQ(cache.GetOrRun("k", [&] { ++runs; return 9; }, failed), 7);
  EXPECT_EQ(runs, 2);
  // Keys are independent; Clear forgets.
  EXPECT_EQ(cache.GetOrRun("other", [&] { ++runs; return 3; }, failed), 3);
  cache.Clear();
  EXPECT_EQ(cache.GetOrRun("k", [&] { ++runs; return 5; }, failed), 5);
}

// --- Encoder colour probe maths ------------------------------------------------------

namespace {

/** A synthetic Surface encoder: a standard conversion, optional clamp / curve, rounded codes. */
std::vector<Vec3> Encode(const std::vector<EncoderPatch>& patches, int matrix, ColorRange range,
                         int bitDepth, double clampChroma = 1e9, double gamma = 1.0) {
  AffineMap c;
  EXPECT_TRUE(StandardEncode(matrix, range, bitDepth, &c));
  const CodeLevels l = LevelsFor(range, bitDepth);
  std::vector<Vec3> out;
  for (const auto& p : patches) {
    Vec3 rgb = p.rgb;
    for (double& v : rgb) v = std::pow(v, gamma);
    Vec3 code = Apply(c, rgb);
    for (int k = 1; k < 3; ++k) {
      code[k] = std::clamp(code[k], l.mid - clampChroma, l.mid + clampChroma);
    }
    for (double& v : code) v = std::round(v);
    out.push_back(code);
  }
  return out;
}

OutputColor Declared(int matrix, ColorRange range, int bitDepth = 8) {
  OutputColor o;
  o.matrix = matrix;
  o.range = range;
  o.bitDepth = bitDepth;
  return o;
}

}  // namespace

TEST(ComposeEncoderColour, CodecThatConvertsAsDeclaredNeedsNothing) {
  const auto patches = EncoderProbePatches();
  for (int matrix : {h273::kMatrixBt601, h273::kMatrixBt709, h273::kMatrixBt2020Ncl}) {
    const auto codes = Encode(patches, matrix, ColorRange::Limited, 8);
    const auto plan =
        PlanEncoderCompensation(patches, codes, Declared(matrix, ColorRange::Limited));
    ASSERT_TRUE(plan.ok) << plan.why;
    EXPECT_TRUE(plan.exact) << plan.why;
    EXPECT_TRUE(plan.identity) << matrix;
    EXPECT_EQ(plan.codec.matrix, matrix);
    EXPECT_EQ(plan.codec.range, ColorRange::Limited);
    EXPECT_LT(plan.fitRmsCodes, 0.5);
    EXPECT_LE(plan.checkErrorCodes, 2.0);
  }
}

TEST(ComposeEncoderColour, Bt709CodecCompensatedForBt601Output) {
  // G0 / G3: the Surface encoders converted with BT.709 whatever was declared.
  const auto patches = EncoderProbePatches();
  const auto codes = Encode(patches, h273::kMatrixBt709, ColorRange::Limited, 8);
  const OutputColor want = Declared(h273::kMatrixBt601, ColorRange::Limited);
  const auto plan = PlanEncoderCompensation(patches, codes, want);
  ASSERT_TRUE(plan.ok) << plan.why;
  EXPECT_FALSE(plan.identity);
  EXPECT_EQ(plan.codec.matrix, h273::kMatrixBt709);
  // 75 % bars need RGB outside 0..1: the compensation is not exact there.
  EXPECT_FALSE(plan.exact);
  EXPECT_GT(plan.maxOutOfRange, 0.0);
  // Through the real codec maths, the compensated RGB lands on BT.601 codes.
  AffineMap codec, d601;
  ASSERT_TRUE(StandardEncode(h273::kMatrixBt709, ColorRange::Limited, 8, &codec));
  ASSERT_TRUE(StandardEncode(h273::kMatrixBt601, ColorRange::Limited, 8, &d601));
  for (const auto& p : patches) {
    if (!p.fit) continue;
    const Vec3 got = PredictEncodedCodes(codec, plan.map, p.rgb);
    const Vec3 ref = Apply(d601, p.rgb);
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(got[k], ref[k], 0.75) << k;
  }
  // Without the compensation the same patches are several codes off.
  double off = 0;
  for (const auto& p : patches) {
    const Vec3 got = Apply(codec, p.rgb);
    const Vec3 ref = Apply(d601, p.rgb);
    for (int k = 0; k < 3; ++k) off = std::max(off, std::fabs(got[k] - ref[k]));
  }
  EXPECT_GT(off, 5.0);
}

TEST(ComposeEncoderColour, RangeMismatchNeedsTheBias) {
  // A full-range converter on a limited-range declaration: only a bias moves
  // black from code 0 to 16, which a 3x3 alone cannot do.
  const auto patches = EncoderProbePatches();
  const auto codes = Encode(patches, h273::kMatrixBt709, ColorRange::Full, 8);
  const auto plan =
      PlanEncoderCompensation(patches, codes, Declared(h273::kMatrixBt709, ColorRange::Limited));
  ASSERT_TRUE(plan.ok) << plan.why;
  EXPECT_FALSE(plan.identity);
  EXPECT_TRUE(plan.exact) << plan.checkErrorCodes;
  EXPECT_EQ(plan.codec.range, ColorRange::Full);
  EXPECT_GT(std::fabs(plan.map.bias[0]) + std::fabs(plan.map.bias[1]) + std::fabs(plan.map.bias[2]),
            0.03);
  // Where the full-range codes of black and white need RGB outside 0..1 the
  // compensation reports it (that part is clamped by the surface).
  EXPECT_GE(plan.maxOutOfRange, 0.0);
  const auto packed = PackToOutputRgba(plan.map.m, plan.map.bias);
  EXPECT_FLOAT_EQ(packed.bias[0], static_cast<float>(plan.map.bias[0]));
  EXPECT_FLOAT_EQ(packed.bias[2], static_cast<float>(plan.map.bias[2]));
}

TEST(ComposeEncoderColour, ClampingOrCurvedConvertersAreRefused) {
  const auto patches = EncoderProbePatches();
  // Saturated chroma clipped by the converter: the checks catch it.
  auto codes = Encode(patches, h273::kMatrixBt709, ColorRange::Limited, 8, 60.0);
  auto plan =
      PlanEncoderCompensation(patches, codes, Declared(h273::kMatrixBt709, ColorRange::Limited));
  EXPECT_FALSE(plan.ok);
  EXPECT_NE(plan.why.find("clamps"), std::string::npos) << plan.why;
  // A converter with a curve (tone mapping) is not affine.
  codes = Encode(patches, h273::kMatrixBt709, ColorRange::Limited, 8, 1e9, 1.6);
  plan = PlanEncoderCompensation(patches, codes, Declared(h273::kMatrixBt709, ColorRange::Limited));
  EXPECT_FALSE(plan.ok);
  EXPECT_NE(plan.why.find("affine"), std::string::npos) << plan.why;
}

TEST(ComposeEncoderColour, TenBitCodes) {
  const auto patches = EncoderProbePatches();
  const auto codes = Encode(patches, h273::kMatrixBt2020Ncl, ColorRange::Limited, 10);
  const auto plan = PlanEncoderCompensation(
      patches, codes, Declared(h273::kMatrixBt2020Ncl, ColorRange::Limited, 10));
  ASSERT_TRUE(plan.ok) << plan.why;
  EXPECT_TRUE(plan.identity);
  EXPECT_EQ(plan.codec.matrix, h273::kMatrixBt2020Ncl);
}

TEST(ComposeEncoderColour, ProbeLayoutFitsEveryEncoder) {
  const EncoderProbeLayout l;
  EXPECT_EQ(static_cast<size_t>(l.cols * l.rows), EncoderProbePatches().size());
  EXPECT_LE(l.cols * l.patch, l.width);
  EXPECT_LE(l.rows * l.patch, l.height);
  EXPECT_GE(l.width, 160);   // MediaTek encoders: >= 160 x 128
  EXPECT_GE(l.height, 128);
  EXPECT_LE(l.width, 512);   // emulator HEVC encoder: <= 512 x 512
  EXPECT_LE(l.height, 512);
  EXPECT_GT(l.patch - 2 * l.margin, 8);
}

TEST(ComposeEncoderColour, SurfaceOutputPlanFollowsTheProbe) {
  const auto patches = EncoderProbePatches();
  const OutputColor d601 = Declared(h273::kMatrixBt601, ColorRange::Limited);
  // The MediaTek encoders (G4 phone probe): BT.709 whatever was declared.
  auto codes = Encode(patches, h273::kMatrixBt709, ColorRange::Limited, 8);
  auto plan = PlanSurfaceOutput(PlanEncoderCompensation(patches, codes, d601), d601);
  EXPECT_TRUE(plan.trusted);
  EXPECT_TRUE(plan.retagged) << plan.why;
  EXPECT_EQ(plan.output.matrix, h273::kMatrixBt709);
  EXPECT_EQ(plan.compensation.m, Identity3());
  // As declared.
  codes = Encode(patches, h273::kMatrixBt601, ColorRange::Limited, 8);
  plan = PlanSurfaceOutput(PlanEncoderCompensation(patches, codes, d601), d601);
  EXPECT_FALSE(plan.retagged);
  EXPECT_EQ(plan.output.matrix, h273::kMatrixBt601);
  EXPECT_EQ(plan.compensation.m, Identity3());
  // The primaries follow a retagged matrix (MediaCodec pairs them in its
  // color-standard): BT.601 = SMPTE 170M, BT.709 = BT.709.
  const OutputColor d709 = Declared(h273::kMatrixBt709, ColorRange::Limited);
  codes = Encode(patches, h273::kMatrixBt601, ColorRange::Limited, 8);
  plan = PlanSurfaceOutput(PlanEncoderCompensation(patches, codes, d709), d709);
  EXPECT_TRUE(plan.retagged);
  EXPECT_EQ(plan.output.matrix, h273::kMatrixBt601);
  EXPECT_EQ(plan.output.primaries, h273::kPrimariesBt601_525);
  EXPECT_EQ(plan.output.tag.primaries, h273::kPrimariesBt601_525);
  // A full-range converter: declared as full range.
  codes = Encode(patches, h273::kMatrixBt709, ColorRange::Full, 8);
  plan = PlanSurfaceOutput(PlanEncoderCompensation(patches, codes, d709), d709);
  EXPECT_TRUE(plan.retagged);
  EXPECT_EQ(plan.output.range, ColorRange::Full);
  EXPECT_EQ(plan.compensation.m, Identity3());
  // A converter that clamps saturated chroma still has a clear matrix (the
  // Unisoc HEVC encoder): retagged, not refused.
  codes = Encode(patches, h273::kMatrixBt601, ColorRange::Limited, 8, 88.0);
  auto probe = PlanEncoderCompensation(patches, codes, d709);
  plan = PlanSurfaceOutput(probe, d709);
  EXPECT_TRUE(plan.trusted) << plan.why;
  EXPECT_TRUE(plan.retagged);
  EXPECT_EQ(plan.output.matrix, h273::kMatrixBt601);
  // A non-standard affine converter (luma gain and lift): compensated.
  {
    AffineMap c;
    ASSERT_TRUE(StandardEncode(h273::kMatrixBt709, ColorRange::Limited, 8, &c));
    std::vector<Vec3> odd;
    for (const auto& p : patches) {
      Vec3 v = Apply(c, p.rgb);
      v[0] = (v[0] - 16) * 1.06 + 16 - 5;
      for (double& x : v) x = std::round(x);
      odd.push_back(v);
    }
    probe = PlanEncoderCompensation(patches, odd, d709);
    EXPECT_FALSE(probe.standard) << probe.codec.errorCodes;
    plan = PlanSurfaceOutput(probe, d709);
    EXPECT_TRUE(plan.trusted) << plan.why << " | " << probe.why << " check=" << probe.checkErrorCodes
                              << " oor=" << probe.maxOutOfRange << " exact=" << probe.exact;
    EXPECT_FALSE(plan.retagged);
    EXPECT_NE(plan.compensation.m, Identity3());
  }
  // An untrusted probe changes nothing and says so.
  codes = Encode(patches, h273::kMatrixBt709, ColorRange::Limited, 8, 1e9, 1.6);
  plan = PlanSurfaceOutput(PlanEncoderCompensation(patches, codes, d709), d709);
  EXPECT_FALSE(plan.trusted);
  EXPECT_EQ(plan.output.matrix, h273::kMatrixBt709);
}
