#include "VideoFrameAccess.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "demux/FfmpegDemuxer.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"
#ifdef HAVE_FFMPEG
#include "encode/FfmpegVideoEncoder.h"
#endif
#include "live/LiveVideoEntry.h"
#include "synth.h"

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#endif

using namespace sherpa_onnx::video;
using sherpa_onnx::video::test::FillIpp;

class ExportSessionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RegisterDecoderFactory([]() {
      return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend());
    });
    RegisterEncoderFactory([]() {
      return std::unique_ptr<EncoderBackend>(new FakeEncoder());
    });
    RegisterFakeDecoderProvidersForTest();
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  std::shared_ptr<OfflineVideoEntry> MakeClip(int frames = 6) {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), frames, 3, false);
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }
};

TEST_F(ExportSessionTest, MissingBuffer) {
  VideoExportOptions opts;
  auto st = VideoExportSession::Run("vid_off_missing", "/tmp/out.mp4", "mp4",
                                    opts, nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrBufferNotFound);
}

TEST_F(ExportSessionTest, RecordingLiveRejected) {
  LiveVideoOptions liveOpts;
  liveOpts.spool.mode = SpoolRetentionMode::None;
  auto live = VideoRegistry::Instance().CreateLive(liveOpts).value;
  ASSERT_NE(live, nullptr);
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(live->id(), "/tmp/out.mp4", "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidState);
  VideoRegistry::Instance().Release(live->id());
}

TEST_F(ExportSessionTest, BadFormatRejected) {
  auto e = MakeClip();
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), "/tmp/out.avi", "avi", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  VideoRegistry::Instance().Release(e->id());
}

#ifdef HAVE_FFMPEG
TEST_F(ExportSessionTest, SecondExportPoolFull) {
  auto hold = sherpa_onnx::codec::CodecArbiter::Instance().TryAcquire(
      sherpa_onnx::codec::ResourceClass::HwVideoEncode, "held-export");
  ASSERT_TRUE(hold.ok()) << hold.status.errorMessage;
  auto e = MakeClip();
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), "/tmp/out.mp4", "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncoderBusy);
  VideoRegistry::Instance().Release(e->id());
}
#endif

#ifndef HAVE_FFMPEG
TEST_F(ExportSessionTest, FfmpegDisabled) {
  auto e = MakeClip();
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), "/tmp/out.mp4", "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrFfmpegDisabled);
  VideoRegistry::Instance().Release(e->id());
}
#else

namespace {

struct ExportFormatCase {
  const char* format;
  const char* ext;
  /** Substring of AVInputFormat.name: mov family vs matroska/webm. */
  const char* demuxerNeedle;
};

void ProbeContainer(const std::string& path, const char* needle,
                    AVCodecID expectedCodec, int expectedW, int expectedH) {
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  AVFormatContext* fmt = nullptr;
  const int opened = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
  av_log_set_level(prevLog);
  ASSERT_GE(opened, 0) << "avformat_open_input " << path;
  std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> hold(
      fmt, [](AVFormatContext* c) { avformat_close_input(&c); });
  av_log_set_level(AV_LOG_QUIET);
  const int probed = avformat_find_stream_info(fmt, nullptr);
  av_log_set_level(prevLog);
  ASSERT_GE(probed, 0) << "find_stream_info";
  ASSERT_NE(fmt->iformat, nullptr);
  ASSERT_NE(fmt->iformat->name, nullptr);
  EXPECT_NE(std::strstr(fmt->iformat->name, needle), nullptr)
      << "iformat=" << fmt->iformat->name << " needle=" << needle;

  AVStream* vs = nullptr;
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      vs = fmt->streams[i];
      break;
    }
  }
  ASSERT_NE(vs, nullptr) << "no video stream";
  EXPECT_EQ(vs->codecpar->codec_id, expectedCodec);
  EXPECT_EQ(vs->codecpar->width, expectedW);
  EXPECT_EQ(vs->codecpar->height, expectedH);
}

}  // namespace

TEST_F(ExportSessionTest, MuxesSyntheticPackets) {
  auto e = MakeClip();
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_test.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.bitrate = 500000;
  int lastPct = -1;
  auto st = VideoExportSession::Run(
      e->id(), path, "mp4", opts, nullptr,
      [&](int percent, int64_t) { lastPct = percent; });
  EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(lastPct, 100);
  FILE* f = fopen(path.c_str(), "rb");
  ASSERT_NE(f, nullptr);
  fseek(f, 0, SEEK_END);
  const long sz = ftell(f);
  fclose(f);
  EXPECT_GT(sz, 32);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportSessionTest, Cancelled) {
  auto e = MakeClip();
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_cancel.mp4";
  unlink(path.c_str());
  std::atomic<bool> cancel{true};
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, &cancel, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrCancelled);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

class ExportFormatReopenTest
    : public ExportSessionTest,
      public ::testing::WithParamInterface<ExportFormatCase> {};

TEST_P(ExportFormatReopenTest, ContainerReopensAsImport) {
  const ExportFormatCase c = GetParam();
  auto e = MakeClip();
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) + "sherpa_export_" +
                           c.format + "." + c.ext;
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::H264;
  opts.bitrate = 500000;
  auto st =
      VideoExportSession::Run(e->id(), path, c.format, opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << c.format << " " << st.errorCode << " "
                     << st.errorMessage;

  ProbeContainer(path, c.demuxerNeedle, AV_CODEC_ID_H264,
                 FakeDecoderBackend::kDefaultWidth,
                 FakeDecoderBackend::kDefaultHeight);

  FfmpegDemuxer demux;
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  auto open = demux.Open(path);
  av_log_set_level(prevLog);
  ASSERT_TRUE(open.ok) << c.format << " FfmpegDemuxer " << open.errorCode << " "
                       << open.errorMessage;
  EXPECT_EQ(demux.track().codec, VideoCodec::H264);
  EXPECT_EQ(demux.track().codedWidth, FakeDecoderBackend::kDefaultWidth);
  EXPECT_EQ(demux.track().codedHeight, FakeDecoderBackend::kDefaultHeight);

  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

INSTANTIATE_TEST_SUITE_P(
    Containers, ExportFormatReopenTest,
    ::testing::Values(ExportFormatCase{"mp4", "mp4", "mov"},
                      ExportFormatCase{"mov", "mov", "mov"},
                      ExportFormatCase{"mkv", "mkv", "matroska"},
                      ExportFormatCase{"webm", "webm", "matroska"}),
    [](const ::testing::TestParamInfo<ExportFormatCase>& info) {
      return info.param.format;
    });

TEST_F(ExportSessionTest, Vp9RequiresWebmOrMkv) {
  auto e = MakeClip();
  ASSERT_NE(e, nullptr);
  VideoExportOptions opts;
  opts.codec = VideoCodec::Vp9;
  auto st = VideoExportSession::Run(e->id(), "/tmp/out.mp4", "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  VideoRegistry::Instance().Release(e->id());
}

#ifdef HAVE_FFMPEG
// Independent of FindSoftwareVp9Encoder: any non-hardware VP9 encoder in the
// linked FFmpeg (it is libvpx; detected by codec id, not by name).
static bool HostFfmpegHasSoftwareVp9Encoder() {
  void* it = nullptr;
  while (const AVCodec* c = av_codec_iterate(&it)) {
    if (c->id == AV_CODEC_ID_VP9 && av_codec_is_encoder(c) &&
        (c->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) == 0) {
      return true;
    }
  }
  return false;
}

TEST(FfmpegVp9EncoderLookup, FoundByCodecIdWhenFfmpegHasLibvpx) {
  const AVCodec* c = FindSoftwareVp9Encoder();
  if (!HostFfmpegHasSoftwareVp9Encoder()) {
    EXPECT_EQ(c, nullptr);
    GTEST_SKIP() << "FFmpeg in use has no software VP9 encoder (no libvpx)";
  }
  ASSERT_NE(c, nullptr) << "FFmpeg has a VP9 encoder but the lookup missed it";
  EXPECT_EQ(c->id, AV_CODEC_ID_VP9);
  EXPECT_TRUE(av_codec_is_encoder(c));
  // The hyphenated name is what FFmpeg registers; the configure component
  // name `libvpx_vp9` is not a lookup key.
  EXPECT_EQ(avcodec_find_encoder_by_name("libvpx_vp9"), nullptr);
  EXPECT_EQ(avcodec_find_encoder_by_name("libvpx-vp9"), c);
}
#endif

TEST_F(ExportSessionTest, WebmVp9ReopensAsImport) {
#ifdef HAVE_FFMPEG
  if (!HostFfmpegHasSoftwareVp9Encoder()) {
    GTEST_SKIP() << "FFmpeg in use has no software VP9 encoder (no libvpx)";
  }
#else
  GTEST_SKIP() << "built without FFmpeg (HAVE_FFMPEG)";
#endif
  RegisterBundledVideoSwEncoders();
  auto e = MakeClip();
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_vp9.webm";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Vp9;
  opts.bitrate = 200000;
  opts.encodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st =
      VideoExportSession::Run(e->id(), path, "webm", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  ProbeContainer(path, "webm", AV_CODEC_ID_VP9, FakeDecoderBackend::kDefaultWidth,
                 FakeDecoderBackend::kDefaultHeight);

  FfmpegDemuxer demux;
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  auto open = demux.Open(path);
  av_log_set_level(prevLog);
  ASSERT_TRUE(open.ok) << open.errorCode << " " << open.errorMessage;
  EXPECT_EQ(demux.track().codec, VideoCodec::Vp9);

  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}


namespace {

/** FakeEncoder that records the configured size and every frame it is fed. */
struct EncoderLog {
  int cfgW = 0;
  int cfgH = 0;
  std::vector<std::pair<int, int>> frameSizes;
  std::vector<uint8_t> firstLuma;  // tightly packed
};

class RecordingEncoder : public FakeEncoder {
 public:
  explicit RecordingEncoder(EncoderLog* log) : log_(log) {}
  Status Configure(const VideoTrackInfo& track, int bitrate) override {
    log_->cfgW = track.codedWidth;
    log_->cfgH = track.codedHeight;
    return FakeEncoder::Configure(track, bitrate);
  }
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    log_->frameSizes.emplace_back(frame.nv12.width, frame.nv12.height);
    if (log_->firstLuma.empty()) {
      for (int y = 0; y < frame.nv12.height; ++y) {
        const uint8_t* row = frame.nv12.y.data + y * frame.nv12.y.stride;
        log_->firstLuma.insert(log_->firstLuma.end(), row,
                               row + frame.nv12.width);
      }
    }
    return FakeEncoder::Encode(frame, out);
  }

 private:
  EncoderLog* log_;
};

}  // namespace

/**
 * Real FFmpeg H.264 decode of a clip with a display rotation and a non-square
 * coded size, exported through a recording encoder.
 */
class RotatedExportTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new RecordingEncoder(&log_));
    });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  void ExportAndVerify(int maxSide, int expectW, int expectH) {
    const std::string src = "test/fixtures/videobuffer/h264_rot90_wide.mp4";
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(src);
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    auto entry = opened.value;
    const std::string path = std::string(::testing::TempDir()) +
                             "sherpa_export_rot_" + std::to_string(maxSide) +
                             ".mp4";
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.maxSide = maxSide;
    opts.includeAudio = false;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    auto st =
        VideoExportSession::Run(entry->id(), path, "mp4", opts, nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(entry->id());
      GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
    }
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

    // Encoder is configured at the upright size and every frame matches it.
    EXPECT_EQ(log_.cfgW, expectW);
    EXPECT_EQ(log_.cfgH, expectH);
    ASSERT_FALSE(log_.frameSizes.empty());
    for (const auto& sz : log_.frameSizes) {
      EXPECT_EQ(sz.first, expectW);
      EXPECT_EQ(sz.second, expectH);
    }
    ProbeContainer(path, "mov", AV_CODEC_ID_H264, expectW, expectH);

    // First exported frame equals the upright source frame (no re-encode loss).
    IterateRequest ireq;
    ireq.sampling = SamplingMode::All;
    ireq.format = VideoPixelFormat::Nv12;
    ireq.maxSide = maxSide;
    ireq.applyTransform = true;
    ireq.packed = true;
    auto it = VideoFrameAccess::Iterate(entry->id(), ireq);
    ASSERT_TRUE(it.ok()) << it.status.errorMessage;
    {
      auto frame = it.value.Next();
      ASSERT_TRUE(frame.ok()) << frame.status.errorMessage;
      const VideoFrameView& v = frame.value.view();
      ASSERT_EQ(v.width, expectW);
      ASSERT_EQ(v.height, expectH);
      ASSERT_EQ(log_.firstLuma.size(), static_cast<size_t>(expectW) * expectH);
      double sum = 0;
      for (int y = 0; y < v.height; ++y) {
        for (int x = 0; x < v.width; ++x) {
          sum += std::abs(static_cast<int>(v.plane[0][y * v.stride[0] + x]) -
                          static_cast<int>(log_.firstLuma[y * v.width + x]));
        }
      }
      EXPECT_LT(sum / (v.width * v.height), 1.0);
    }
    unlink(path.c_str());
    VideoRegistry::Instance().Release(entry->id());
  }

  EncoderLog log_;
};

TEST_F(RotatedExportTest, ExportsAtUprightSize) { ExportAndVerify(0, 16, 32); }

TEST_F(RotatedExportTest, MaxSideCapsUprightSize) { ExportAndVerify(16, 8, 16); }

#endif
