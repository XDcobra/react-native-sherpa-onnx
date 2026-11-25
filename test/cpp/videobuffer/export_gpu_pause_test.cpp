// G5: the composited still, and the GPU export's pause (iOS background: the gate closes) and its one
// start-over when a pause broke the attempt (the GPU refused frames, or
// VideoToolbox came back with other parameter sets).

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "encode/EncoderBackend.h"
#include "encode/ExportGate.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"
#include "synth.h"

extern "C" {
#include <libavformat/avformat.h>
}

using namespace sherpa_onnx::video;

namespace {

int CountVideoPackets(const std::string& path) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return -1;
  avformat_find_stream_info(fmt, nullptr);
  int n = 0;
  AVPacket* pkt = av_packet_alloc();
  while (av_read_frame(fmt, pkt) >= 0) {
    if (fmt->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) ++n;
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  avformat_close_input(&fmt);
  return n;
}

/** Closes the gate at frame `at` and opens it again after `ms` from another thread. */
class PausingEncoder : public FakeEncoder {
 public:
  PausingEncoder(int at, int ms, std::thread* opener) : at_(at), ms_(ms), opener_(opener) {}
  Status Encode(const RawFrame& f, std::vector<EncodedPacket>* out) override {
    if (++frames_ == at_) {
      ExportGate::Instance().SetOpen(false);
      const int ms = ms_;
      *opener_ = std::thread([ms] {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        ExportGate::Instance().SetOpen(true);
      });
    }
    return FakeEncoder::Encode(f, out);
  }

 private:
  int at_;
  int ms_;
  std::thread* opener_;
  int frames_ = 0;
};

/** Fails like a VideoToolbox session recreated with other parameter sets. */
class RestartingEncoder : public FakeEncoder {
 public:
  RestartingEncoder(int at, bool* armed) : at_(at), armed_(armed) {}
  Status Encode(const RawFrame& f, std::vector<EncodedPacket>* out) override {
    if (*armed_ && ++frames_ == at_) {
      return Status::Fail(kErrExportRestart, "other parameter sets");
    }
    return FakeEncoder::Encode(f, out);
  }

 private:
  int at_;
  bool* armed_;
  int frames_ = 0;
};

class ExportGpuPauseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RegisterDecoderFactory([]() { return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend()); });
    RegisterFakeDecoderProvidersForTest();
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
    ExportGate::Instance().SetOpen(true);
  }
  void TearDown() override {
    ExportGate::Instance().SetOpen(true);
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }
  std::shared_ptr<OfflineVideoEntry> MakeClip(int frames) {
    auto src = std::make_unique<MemoryPacketSource>();
    test::FillIpp(src.get(), frames, 3, false);
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }
};

}  // namespace

TEST_F(ExportGpuPauseTest, AClosedGateIsAPauseThenTheExportGoesOn) {
  std::thread opener;
  RegisterEncoderFactory(
      [&opener]() { return std::unique_ptr<EncoderBackend>(new PausingEncoder(10, 150, &opener)); });
  auto e = MakeClip(40);
  const std::string path = std::string(::testing::TempDir()) + "gpu_pause.mp4";
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::vector<ExportPhase> phases;
  std::vector<int> pcts;
  const auto t0 = std::chrono::steady_clock::now();
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr,
                                    [&](int p, int64_t, ExportPhase ph) {
                                      pcts.push_back(p);
                                      phases.push_back(ph);
                                    });
  if (opener.joinable()) opener.join();
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_GE(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(140))
      << "the export waited while the gate was closed";
  const auto paused = std::find(phases.begin(), phases.end(), ExportPhase::Paused);
  ASSERT_NE(paused, phases.end());
  EXPECT_NE(std::find(paused, phases.end(), ExportPhase::Resumed), phases.end())
      << "resumed after paused";
  for (size_t i = 1; i < pcts.size(); ++i) EXPECT_GE(pcts[i], pcts[i - 1]);
  EXPECT_LT(pcts[static_cast<size_t>(paused - phases.begin())], 100);
  EXPECT_EQ(opts.report.pauses, 1);
  EXPECT_EQ(CountVideoPackets(path), 40) << "every frame once, nothing lost in the pause";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportGpuPauseTest, ABrokenAttemptStartsOverOnce) {
  bool armed = true;
  int made = 0;
  RegisterEncoderFactory([&]() {
    // The second attempt's encoder no longer fails.
    armed = made++ == 0;
    return std::unique_ptr<EncoderBackend>(new RestartingEncoder(5, &armed));
  });
  auto e = MakeClip(30);
  const std::string path = std::string(::testing::TempDir()) + "gpu_restart.mp4";
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::vector<ExportPhase> phases;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr,
                                    [&](int, int64_t, ExportPhase ph) { phases.push_back(ph); });
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(made, 2) << "one start-over";
  EXPECT_NE(std::find(phases.begin(), phases.end(), ExportPhase::Resumed), phases.end());
  EXPECT_EQ(CountVideoPackets(path), 30);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportGpuPauseTest, BrokenTwiceFailsAndLeavesNoFile) {
  bool armed = true;
  RegisterEncoderFactory(
      [&]() { return std::unique_ptr<EncoderBackend>(new RestartingEncoder(5, &armed)); });
  auto e = MakeClip(30);
  const std::string path = std::string(::testing::TempDir()) + "gpu_restart_twice.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncodeFailed);
  EXPECT_NE(access(path.c_str(), F_OK), 0) << "no partial file";
  VideoRegistry::Instance().Release(e->id());
}

namespace {

/** A decoder whose session VideoToolbox invalidated (iOS background) after `at` packets. */
class SessionLostDecoder : public FakeDecoderBackend {
 public:
  explicit SessionLostDecoder(int at) : at_(at) {}
  Status Submit(const EncodedPacket& packet) override {
    if (++submitted_ > at_) return Status::Fail(kDecoderSessionLostCode, "vt session");
    return FakeDecoderBackend::Submit(packet);
  }

 private:
  int at_;
  int submitted_ = 0;
};

}  // namespace

// X-4: a decoder session lost to the background (its packets refused with
// "invalid-session") breaks the attempt like a pause does: the export starts
// over once, with a new decoder, also when the gate never closed meanwhile.
TEST_F(ExportGpuPauseTest, ALostDecoderSessionStartsTheExportOver) {
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  int made = 0;
  RegisterDecoderFactory([&made]() {
    return std::unique_ptr<DecoderBackend>(made++ == 0 ? new SessionLostDecoder(10)
                                                       : new FakeDecoderBackend());
  });
  auto e = MakeClip(30);
  const std::string path = std::string(::testing::TempDir()) + "gpu_decoder_lost.mp4";
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::vector<ExportPhase> phases;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr,
                                    [&](int, int64_t, ExportPhase ph) { phases.push_back(ph); });
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_GE(made, 2) << "a new decoder for the second attempt";
  EXPECT_NE(std::find(phases.begin(), phases.end(), ExportPhase::Resumed), phases.end());
  EXPECT_EQ(CountVideoPackets(path), 30);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// --- exportVideoFrame: the composited still (G5) ------------------------------

#include "encode/GpuExportVideo.h"
#include "image/ImageRegistry.h"

namespace {

constexpr int64_t kF = 33333;

/** RGB of the still's centre pixel. */
std::array<int, 3> CentreRgb(const std::string& img) {
  int w = 0, h = 0;
  const uint8_t* p = sherpa_onnx::image::ImageRegistry::Instance().GetFrameRgbPtr(img, 0, &w, &h);
  EXPECT_NE(p, nullptr);
  if (!p) return {-1, -1, -1};
  const uint8_t* c = p + (static_cast<size_t>(h / 2) * w + w / 2) * 3;
  return {c[0], c[1], c[2]};
}

int GreyOf(int64_t sourceFrame) {
  return static_cast<int>(std::lround((FakeDecoderBackend::IdentityLuma(sourceFrame) - 16) * 255.0 / 219.0));
}

}  // namespace

TEST_F(ExportGpuPauseTest, StillIsTheExportsFrameOfTheComposition) {
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.segments = {{20 * kF, 25 * kF}, ExportRange::Blank(3 * kF), {0, 5 * kF}};
  struct Want {
    int64_t outFrame;
    int64_t source;  // -1: blank
  };
  for (const Want w : {Want{2, 22}, Want{6, -1}, Want{9, 1}}) {
    std::string img;
    // The middle of output frame k on the output timeline.
    auto st = RenderGpuExportStill(e->id(), w.outFrame * kF + kF / 2, opts, &img);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    const auto rgb = CentreRgb(img);
    const int grey = w.source < 0 ? 0 : GreyOf(w.source);
    for (int c : rgb) EXPECT_NEAR(c, grey, 1) << "output frame " << w.outFrame;
    sherpa_onnx::image::ImageRegistry::Instance().Release(img);
  }
  VideoRegistry::Instance().Release(e->id());
}

// G6: timeline thumbnails are the composition's frames at the times asked
// (the still's rule), small, one image buffer for the batch, in the order
// asked (a time going back seeks), a blank stays black.
TEST_F(ExportGpuPauseTest, ThumbnailsAreTheCompositionsFramesAtTheirTimes) {
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.segments = {{20 * kF, 25 * kF}, ExportRange::Blank(3 * kF), {0, 5 * kF}};
  opts.maxSide = 32;
  // Output frames 0, 2, 6 (blank), 9, then back to 1.
  const std::vector<int64_t> times = {kF / 2, 2 * kF + kF / 2, 6 * kF + kF / 2,
                                      9 * kF + kF / 2, kF + kF / 2};
  const std::vector<int64_t> want = {20, 22, -1, 1, 21};
  GpuThumbnails th;
  auto st = RenderGpuThumbnails(e->id(), times, opts, &th);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(std::max(th.width, th.height), 32);
  ASSERT_EQ(th.sourceFrames, want);
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  sherpa_onnx::image::ImageBufferInfo info;
  ASSERT_TRUE(reg.GetInfo(th.imageBufferId, info));
  ASSERT_EQ(info.frameCount, static_cast<int>(times.size()));
  for (size_t i = 0; i < times.size(); ++i) {
    int w = 0, h = 0;
    const uint8_t* p = reg.GetFrameRgbPtr(th.imageBufferId, static_cast<int>(i), &w, &h);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(w, th.width);
    const uint8_t* c = p + (static_cast<size_t>(h / 2) * w + w / 2) * 3;
    const int grey = want[i] < 0 ? 0 : GreyOf(want[i]);
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(c[k], grey, 1) << "thumbnail " << i;
  }
  reg.Release(th.imageBufferId);
  // Out of range is refused before any GPU work.
  GpuThumbnails none;
  EXPECT_EQ(RenderGpuThumbnails(e->id(), {40 * kF}, opts, &none).errorCode, kErrFrameOutOfRange);
  VideoRegistry::Instance().Release(e->id());
}

// X-16: the canvas colour crosses as the caller's string and reaches the
// thumbnails' bars (the 64x48 clip fitted on a 32x64 canvas: bars top and
// bottom); a colour with alpha is refused.
TEST_F(ExportGpuPauseTest, ThumbnailsShowTheCanvasColourString) {
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  auto e = MakeClip(10);
  VideoExportOptions opts;
  opts.maxSide = 64;
  opts.framing.numbers = {32, 64, 2, 0, 2, 0.5, 0.5, 1, 0};
  opts.framing.canvasColor = "#e64d1a";
  GpuThumbnails th;
  auto st = RenderGpuThumbnails(e->id(), {kF / 2}, opts, &th);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(th.width, 32);
  ASSERT_EQ(th.height, 64);
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  int w = 0, h = 0;
  const uint8_t* p = reg.GetFrameRgbPtr(th.imageBufferId, 0, &w, &h);
  ASSERT_NE(p, nullptr);
  const int want[3] = {0xe6, 0x4d, 0x1a};
  for (int k = 0; k < 3; ++k) EXPECT_NEAR(p[k], want[k], 3) << "corner channel " << k;
  reg.Release(th.imageBufferId);
  opts.framing.canvasColor = "#e64d1a80";
  GpuThumbnails refused;
  st = RenderGpuThumbnails(e->id(), {kF / 2}, opts, &refused);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_EQ(st.errorMessage,
            "canvas.background.color has no alpha: use '#rgb' or '#rrggbb'");
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportGpuPauseTest, StillWithoutACompositionIsTheClipFrameNearestToTheTime) {
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.maxSide = 32;
  std::string img;
  // A time a little before frame 10's pts (a rounded time) is frame 10: the
  // nearest frame, as before G5.
  auto st = RenderGpuExportStill(e->id(), 10 * kF - 100, opts, &img);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  int w = 0, h = 0;
  ASSERT_NE(sherpa_onnx::image::ImageRegistry::Instance().GetFrameRgbPtr(img, 0, &w, &h), nullptr);
  EXPECT_EQ(std::max(w, h), 32) << "rendered at maxSide";
  for (int c : CentreRgb(img)) EXPECT_NEAR(c, GreyOf(10), 1);
  sherpa_onnx::image::ImageRegistry::Instance().Release(img);
  EXPECT_EQ(RenderGpuExportStill(e->id(), 31 * kF, opts, &img).errorCode, kErrFrameOutOfRange);
  VideoRegistry::Instance().Release(e->id());
}

#if defined(__APPLE__)
#include <CoreVideo/CoreVideo.h>

#include "VideoToolboxEncoder.h"

// X-4: VideoToolbox invalidates the compression session in the background
// while frames are inside it. The encoder makes a new session and goes on: the
// dead session's frames (they come back failed while it is torn down) neither
// fail the new session's frames nor count as in flight for it.
TEST(VideoToolboxEncoderSession, AnInvalidatedSessionIsRecreatedAndTheFramesGoOn) {
  VideoToolboxEncoder enc;
  ASSERT_TRUE(enc.SetInputMode(EncoderInput::PixelBufferPool));
  VideoTrackInfo t;
  t.codec = VideoCodec::H264;
  t.codedWidth = 256;
  t.codedHeight = 144;
  t.nominalFps = {30, 1};
  const Status cs = enc.Configure(t, 1'000'000);
  if (!cs.ok) GTEST_SKIP() << "no VideoToolbox H.264 encoder: " << cs.errorMessage;
  std::vector<EncodedPacket> out;
  auto encodeOne = [&](int i) -> Status {
    void* pb = enc.CreatePoolPixelBuffer();
    if (pb == nullptr) {
      // An invalidated session has no pool: a buffer of the same format.
      CFDictionaryRef empty = CFDictionaryCreate(nullptr, nullptr, nullptr, 0,
                                                 &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
      const void* keys[] = {kCVPixelBufferIOSurfacePropertiesKey};
      const void* values[] = {empty};
      CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, values, 1,
                                                 &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
      CVPixelBufferRef b = nullptr;
      CVPixelBufferCreate(nullptr, t.codedWidth, t.codedHeight,
                          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, attrs, &b);
      CFRelease(attrs);
      CFRelease(empty);
      pb = b;
    }
    if (pb == nullptr) return Status::Fail(kErrInvalidState, "no pixel buffer");
    Status st = enc.EncodePixelBuffer(pb, int64_t{i} * 33333, &out);
    CVPixelBufferRelease(static_cast<CVPixelBufferRef>(pb));
    return st;
  };
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(encodeOne(i).ok) << i;
  enc.InvalidateSessionForTest();
  for (int i = 4; i < 20; ++i) {
    const Status st = encodeOne(i);
    ASSERT_TRUE(st.ok) << "frame " << i << ": " << st.errorMessage;
  }
  const Status fs = enc.Flush(&out);
  ASSERT_TRUE(fs.ok) << fs.errorMessage;
  EXPECT_EQ(enc.recreations(), 1);
  int after = 0;
  for (const auto& p : out) after += p.ptsUs >= 4 * 33333 ? 1 : 0;
  EXPECT_EQ(after, 16) << "every frame after the loss came out of the new session";
  enc.Close();
}
#endif
