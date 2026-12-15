#include "OfflineVideoEntry.h"
#include "VideoFrameAccess.h"
#include "VideoPacketReader.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "decode/FakeDecoder.h"
#include "decode/FfmpegVideoDecoder.h"
#include "demux/BitstreamUtil.h"
#include "demux/FfmpegDemuxer.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/GpuExportVideo.h"
#include "encode/VideoExportSession.h"
#include "encode/ExportMux.h"
#ifdef HAVE_FFMPEG
#include "encode/FfmpegVideoEncoder.h"
#endif
#include "live/LiveVideoEntry.h"
#include "synth.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <fstream>
#include <functional>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <tuple>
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
using sherpa_onnx::video::compose::FramingWire;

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
  EXPECT_EQ(st.errorCode, sherpa_onnx::codec::kErrVideoEncoderBusy);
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

// The last frame of an export ends where the export ends: a composition whose
// end (here 1.083334 s, a 60 fps piece last) falls inside a 30 fps frame writes
// a shorter last packet, so the video is not longer than its sound.
TEST(ExportMuxDuration, TheLastPacketEndsWhereTheExportEnds) {
  constexpr int64_t kFrame = 33333;
  EXPECT_EQ(VideoPacketDurationUs(0, kFrame, 1'100'000), kFrame);
  EXPECT_EQ(VideoPacketDurationUs(1'066'667, kFrame, 1'083'334), 16'667);
  EXPECT_EQ(VideoPacketDurationUs(1'066'667, kFrame, 1'100'000), kFrame) << "a whole frame fits";
  EXPECT_EQ(VideoPacketDurationUs(1'066'667, kFrame, 0), kFrame) << "unknown end";
  EXPECT_EQ(VideoPacketDurationUs(1'066'667, 0, 0), 33333) << "no rate: the default frame";
  EXPECT_EQ(VideoPacketDurationUs(2'000'000, kFrame, 1'000'000), kFrame)
      << "past the end: unchanged";
}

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
      [&](int percent, int64_t, ExportPhase) { lastPct = percent; });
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

namespace {
/** Encodes like FakeEncoder, then fails or raises the cancel flag at frame N. */
class StoppingEncoder : public FakeEncoder {
 public:
  StoppingEncoder(int stopAt, std::atomic<bool>* cancel)
      : stopAt_(stopAt), cancel_(cancel) {}
  Status Encode(const RawFrame& frame,
                std::vector<EncodedPacket>* out) override {
    if (++calls_ == stopAt_) {
      if (cancel_ != nullptr) {
        cancel_->store(true);
      } else {
        return Status::Fail(kErrEncodeFailed, "enc input");
      }
    }
    return FakeEncoder::Encode(frame, out);
  }

 private:
  int stopAt_;
  std::atomic<bool>* cancel_;
  int calls_ = 0;
};

bool FileExists(const std::string& path) {
  return access(path.c_str(), F_OK) == 0;
}
}  // namespace

// A failure after the header was written must not leave a playable partial
// file at the output path.
TEST_F(ExportSessionTest, EncoderFailureMidwayLeavesNoFile) {
  RegisterEncoderFactory([]() {
    return std::unique_ptr<EncoderBackend>(new StoppingEncoder(5, nullptr));
  });
  auto e = MakeClip(12);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_fail_midway.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncodeFailed);
  EXPECT_FALSE(FileExists(path));
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportSessionTest, CancelMidwayLeavesNoFile) {
  std::atomic<bool> cancel{false};
  RegisterEncoderFactory([&cancel]() {
    return std::unique_ptr<EncoderBackend>(new StoppingEncoder(5, &cancel));
  });
  auto e = MakeClip(12);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_cancel_midway.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, &cancel, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrCancelled);
  EXPECT_FALSE(FileExists(path));
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportSessionTest, SuccessKeepsTheFile) {
  auto e = MakeClip(12);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_keeps.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  EXPECT_TRUE(st.ok) << st.errorCode;
  EXPECT_TRUE(FileExists(path));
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
  // Six frames: shorter than libvpx's default look-ahead, so this also checks
  // that the encoder emits a packet per frame.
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

/**
 * Stands in for a hardware HEVC encoder: codec config is VPS/SPS/PPS in
 * Annex-B and every packet is an Annex-B access unit. It replays the packets
 * of a real HEVC clip so the exported file can be decoded again.
 */
class AnnexBHevcReplayEncoder : public EncoderBackend {
 public:
  /** `lateConfig`: hold the config back until end of stream, like a hardware
   *  encoder that has not filled its pipeline. */
  explicit AnnexBHevcReplayEncoder(bool lateConfig = false,
                                   bool inBandParams = false)
      : late_(lateConfig), inBand_(inBandParams) {}
  Status Configure(const VideoTrackInfo&, int) override {
    auto r = OfflineVideoEntry::OpenFile(
        "test/fixtures/videobuffer/hevc_basic.mp4", "/tmp");
    if (!r.ok()) return r.status;
    entry_ = r.value;
    reader_ = std::make_unique<VideoPacketReader>(entry_);
    auto st = reader_->SeekToKeyframe(0);
    if (!st.ok) return st;
    BitstreamUtil::AnnexBCsd csd;
    st = BitstreamUtil::MakeAnnexBCsd(VideoCodec::Hevc,
                                      entry_->packets()->track().codecConfig,
                                      &csd);
    if (!st.ok) return st;
    config_ = csd.csd0;
    return Status::Ok();
  }
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    auto pkt = reader_->Next(0);
    if (!pkt.ok()) return pkt.status;
    EncodedPacket p = pkt.value;
    p.ptsUs = frame.ptsUs;
    p.dtsUs = frame.ptsUs;
    std::vector<uint8_t> annexb;
    auto st = BitstreamUtil::AvccToAnnexB(p.payload.data(), p.payload.size(),
                                          &annexb);
    if (!st.ok) return st;
    if (inBand_ && (p.flags & kSampleKey)) {
      // Some MediaCodec encoders repeat VPS/SPS/PPS in front of key frames.
      annexb.insert(annexb.begin(), config_.begin(), config_.end());
    }
    p.payload = std::move(annexb);
    // A late-config encoder also holds its packets until end of stream.
    (late_ ? held_ : *out).push_back(std::move(p));
    return Status::Ok();
  }
  Status Flush(std::vector<EncodedPacket>* out) override {
    released_ = true;
    for (auto& p : held_) out->push_back(std::move(p));
    held_.clear();
    return Status::Ok();
  }
  void Close() override {}
  std::vector<uint8_t> CodecConfig() const override {
    return late_ && !released_ ? std::vector<uint8_t>() : config_;
  }

 private:
  bool late_ = false;
  bool inBand_ = false;
  bool released_ = false;
  std::vector<EncodedPacket> held_;
  std::shared_ptr<OfflineVideoEntry> entry_;
  std::unique_ptr<VideoPacketReader> reader_;
  std::vector<uint8_t> config_;
};

}  // namespace

// MediaCodec encoders hand over Annex-B parameter sets and access units. The
// muxer must be given a self-consistent HEVC stream, or it rewrites the
// samples to nothing: the file opens, reports every frame, and decodes none.
class HevcAnnexBExportTest : public ExportSessionTest,
                             public ::testing::WithParamInterface<const char*> {
};

TEST_P(HevcAnnexBExportTest, EncoderOutputDecodesAfterExport) {
  const std::string format = GetParam();
  RegisterBundledVideoSwDecoders();
  {
    FfmpegVideoDecoder probe;
    VideoTrackInfo t;
    t.codec = VideoCodec::Hevc;
    auto cs = probe.Configure(t);
    if (!cs.ok && cs.errorCode == kErrSwDecoderDisabled) {
      GTEST_SKIP() << "host libav has no HEVC decoder";
    }
  }
  if (!std::ifstream("test/fixtures/videobuffer/hevc_basic.mp4").good()) {
    GTEST_SKIP() << "missing hevc_basic.mp4";
  }
  RegisterEncoderFactory([]() {
    return std::unique_ptr<EncoderBackend>(new AnnexBHevcReplayEncoder());
  });
  RegisterFakeEncoderProvidersForTest();
  constexpr int kFrames = 6;
  auto e = MakeClip(kFrames);
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_hevc_annexb." + format;
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Hevc;
  opts.bitrate = 200000;
  opts.audioSource = ExportAudioSource::None;
  auto st = VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  VideoRegistry::Instance().Release(e->id());

  auto r = OfflineVideoEntry::OpenFile(path, "/tmp");
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  FfmpegVideoDecoder dec;
  ASSERT_TRUE(dec.Configure(r.value->packets()->track()).ok);
  VideoPacketReader reader(r.value);
  ASSERT_TRUE(reader.SeekToKeyframe(0).ok);
  int frames = 0;
  int packets = 0;
  size_t bytes = 0;
  for (;;) {
    auto pkt = reader.Next(0);
    if (!pkt.ok()) break;
    ++packets;
    bytes += pkt.value.payload.size();
    ASSERT_TRUE(dec.Submit(pkt.value).ok);
    DecodedRawFrame fr;
    while (dec.Receive(&fr)) ++frames;
  }
  (void)dec.SignalEnd();
  DecodedRawFrame fr;
  while (dec.Receive(&fr)) ++frames;
  EXPECT_EQ(packets, kFrames);
  EXPECT_GT(bytes, static_cast<size_t>(kFrames) * 8) << "samples were emptied";
  EXPECT_EQ(frames, kFrames);
  unlink(path.c_str());
}

INSTANTIATE_TEST_SUITE_P(Containers, HevcAnnexBExportTest,
                         ::testing::Values("mp4", "mov", "mkv"),
                         [](const ::testing::TestParamInfo<const char*>& info) {
                           return std::string(info.param);
                         });

namespace {

/**
 * Stands in for the VideoToolbox HEVC encoder: codec config is the hvcC record
 * and every packet is a 4-byte length-prefixed access unit. Each sample leads
 * with an SEI NAL of `seiLen` payload bytes, so a sample has several NAL units
 * and, for a payload of 256..511 bytes, its first four bytes read
 * `00 00 01 xx` (a NAL length that also looks like an Annex-B start code).
 * With `inBandParams` the sample also carries VPS/SPS/PPS, as some encoders
 * put in front of every key frame.
 */
class LengthPrefixedHevcReplayEncoder : public EncoderBackend {
 public:
  LengthPrefixedHevcReplayEncoder(int seiPayload, bool inBandParams)
      : sei_(seiPayload), inBand_(inBandParams) {}
  Status Configure(const VideoTrackInfo&, int) override {
    auto r = OfflineVideoEntry::OpenFile(
        "test/fixtures/videobuffer/hevc_basic.mp4", "/tmp");
    if (!r.ok()) return r.status;
    entry_ = r.value;
    reader_ = std::make_unique<VideoPacketReader>(entry_);
    auto st = reader_->SeekToKeyframe(0);
    if (!st.ok) return st;
    config_ = entry_->packets()->track().codecConfig;
    if (BitstreamUtil::NalLengthSize(VideoCodec::Hevc, config_) != 4) {
      return Status::Fail(kErrInvalidArgument, "fixture is not 4-byte framed");
    }
    return Status::Ok();
  }
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    auto pkt = reader_->Next(0);
    if (!pkt.ok()) return pkt.status;
    EncodedPacket p = pkt.value;
    p.ptsUs = frame.ptsUs;
    p.dtsUs = frame.ptsUs;
    std::vector<uint8_t> sample;
    auto addNal = [&](const std::vector<uint8_t>& nal) {
      const uint32_t n = static_cast<uint32_t>(nal.size());
      sample.insert(sample.end(), {static_cast<uint8_t>(n >> 24),
                                   static_cast<uint8_t>(n >> 16),
                                   static_cast<uint8_t>(n >> 8),
                                   static_cast<uint8_t>(n)});
      sample.insert(sample.end(), nal.begin(), nal.end());
    };
    if (inBand_ && (p.flags & kSampleKey)) {
      std::vector<std::vector<uint8_t>> vps, sps, pps;
      auto st = BitstreamUtil::ExtractHevcParameterSets(config_, &vps, &sps, &pps);
      if (!st.ok) return st;
      for (const auto* set : {&vps, &sps, &pps}) {
        for (const auto& nal : *set) addNal(nal);
      }
    }
    // Prefix SEI, user_data_unregistered: type 5, size in 0xFF-run form.
    std::vector<uint8_t> sei = {0x4E, 0x01, 0x05};
    int left = sei_;
    while (left >= 255) {
      sei.push_back(0xFF);
      left -= 255;
    }
    sei.push_back(static_cast<uint8_t>(left));
    sei.insert(sei.end(), static_cast<size_t>(sei_), 0x55);
    sei.push_back(0x80);
    addNal(sei);
    sample.insert(sample.end(), p.payload.begin(), p.payload.end());
    p.payload = std::move(sample);
    out->push_back(std::move(p));
    return Status::Ok();
  }
  Status Flush(std::vector<EncodedPacket>*) override { return Status::Ok(); }
  void Close() override {}
  std::vector<uint8_t> CodecConfig() const override { return config_; }

 private:
  int sei_;
  bool inBand_;
  std::shared_ptr<OfflineVideoEntry> entry_;
  std::unique_ptr<VideoPacketReader> reader_;
  std::vector<uint8_t> config_;
};

struct HevcExportResult {
  int packets = 0;
  int frames = 0;
  int inBandParamNals = 0;
  uint32_t codecTag = 0;
};

/** Re-opens an exported HEVC file and decodes every sample. */
void DecodeExportedHevc(const std::string& path, HevcExportResult* res) {
  AVFormatContext* fmt = nullptr;
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  ASSERT_GE(avformat_open_input(&fmt, path.c_str(), nullptr, nullptr), 0);
  av_log_set_level(prevLog);
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      res->codecTag = fmt->streams[i]->codecpar->codec_tag;
    }
  }
  avformat_close_input(&fmt);

  auto r = OfflineVideoEntry::OpenFile(path, "/tmp");
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  FfmpegVideoDecoder dec;
  ASSERT_TRUE(dec.Configure(r.value->packets()->track()).ok);
  VideoPacketReader reader(r.value);
  ASSERT_TRUE(reader.SeekToKeyframe(0).ok);
  for (;;) {
    auto pkt = reader.Next(0);
    if (!pkt.ok()) break;
    ++res->packets;
    const auto& pl = pkt.value.payload;
    for (size_t i = 0; i + 4 <= pl.size();) {
      const uint32_t n = (uint32_t(pl[i]) << 24) | (uint32_t(pl[i + 1]) << 16) |
                         (uint32_t(pl[i + 2]) << 8) | pl[i + 3];
      i += 4;
      if (i + n > pl.size() || n == 0) break;
      const int type = (pl[i] >> 1) & 0x3f;
      if (type >= 32 && type <= 34) ++res->inBandParamNals;
      i += n;
    }
    ASSERT_TRUE(dec.Submit(pkt.value).ok);
    DecodedRawFrame fr;
    while (dec.Receive(&fr)) ++res->frames;
  }
  (void)dec.SignalEnd();
  DecodedRawFrame fr;
  while (dec.Receive(&fr)) ++res->frames;
}

bool HostHasHevcDecoder() {
  RegisterBundledVideoSwDecoders();
  FfmpegVideoDecoder probe;
  VideoTrackInfo t;
  t.codec = VideoCodec::Hevc;
  auto cs = probe.Configure(t);
  return !(!cs.ok && cs.errorCode == kErrSwDecoderDisabled) &&
         std::ifstream("test/fixtures/videobuffer/hevc_basic.mp4").good();
}

}  // namespace

// VideoToolbox emits length-prefixed samples. A NAL of 256..511 bytes starts
// `00 00 01 xx`, which the framing check used to take for an Annex-B start
// code, so the sample was "converted" and every NAL came out corrupt.
class HevcLengthPrefixedExportTest
    : public ExportSessionTest,
      public ::testing::WithParamInterface<std::tuple<const char*, int>> {};

TEST_P(HevcLengthPrefixedExportTest, EveryFrameDecodesAfterExport) {
  const std::string format = std::get<0>(GetParam());
  const int sei = std::get<1>(GetParam());
  if (!HostHasHevcDecoder()) GTEST_SKIP() << "no HEVC decoder or fixture";
  RegisterEncoderFactory([sei]() {
    return std::unique_ptr<EncoderBackend>(
        new LengthPrefixedHevcReplayEncoder(sei, false));
  });
  RegisterFakeEncoderProvidersForTest();
  constexpr int kFrames = 6;
  auto e = MakeClip(kFrames);
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_hevc_lp." + format;
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Hevc;
  opts.bitrate = 200000;
  opts.audioSource = ExportAudioSource::None;
  auto st = VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  VideoRegistry::Instance().Release(e->id());
  HevcExportResult res;
  DecodeExportedHevc(path, &res);
  EXPECT_EQ(res.packets, kFrames);
  EXPECT_EQ(res.frames, kFrames);
  unlink(path.c_str());
}

INSTANTIATE_TEST_SUITE_P(
    Containers, HevcLengthPrefixedExportTest,
    ::testing::Combine(::testing::Values("mp4", "mov", "mkv"),
                       // 20: first NAL length < 256; 300: reads 00 00 01 xx;
                       // 5 and 2000: other prefix shapes.
                       ::testing::Values(20, 300, 2000)),
    [](const ::testing::TestParamInfo<std::tuple<const char*, int>>& info) {
      return std::string(std::get<0>(info.param)) + "_sei" +
             std::to_string(std::get<1>(info.param));
    });

// Apple players need `hvc1`: the parameter sets live in the hvcC box and the
// samples carry none. The default FFmpeg picks for HEVC is `hev1`.
class HevcSampleEntryTest
    : public ExportSessionTest,
      public ::testing::WithParamInterface<std::tuple<const char*, bool, bool>> {
};

TEST_P(HevcSampleEntryTest, Mp4AndMovAreTaggedHvc1WithoutInBandParameterSets) {
  const std::string format = std::get<0>(GetParam());
  const bool annexB = std::get<1>(GetParam());
  const bool inBand = std::get<2>(GetParam());
  if (!HostHasHevcDecoder()) GTEST_SKIP() << "no HEVC decoder or fixture";
  RegisterEncoderFactory([annexB, inBand]() {
    if (annexB) {
      return std::unique_ptr<EncoderBackend>(
          new AnnexBHevcReplayEncoder(false, inBand));
    }
    return std::unique_ptr<EncoderBackend>(
        new LengthPrefixedHevcReplayEncoder(20, inBand));
  });
  RegisterFakeEncoderProvidersForTest();
  constexpr int kFrames = 6;
  auto e = MakeClip(kFrames);
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_hevc_tag." + format;
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Hevc;
  opts.bitrate = 200000;
  opts.audioSource = ExportAudioSource::None;
  auto st = VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  VideoRegistry::Instance().Release(e->id());
  HevcExportResult res;
  DecodeExportedHevc(path, &res);
  EXPECT_EQ(res.frames, kFrames);
  if (format == "mkv") {
    EXPECT_NE(res.codecTag, MKTAG('h', 'v', 'c', '1'));
  } else {
    EXPECT_EQ(res.codecTag, MKTAG('h', 'v', 'c', '1'));
    EXPECT_EQ(res.inBandParamNals, 0) << "hvc1 samples must not carry VPS/SPS/PPS";
  }
  unlink(path.c_str());
}

INSTANTIATE_TEST_SUITE_P(
    Containers, HevcSampleEntryTest,
    ::testing::Combine(::testing::Values("mp4", "mov", "mkv"),
                       ::testing::Bool(), ::testing::Bool()),
    [](const ::testing::TestParamInfo<std::tuple<const char*, bool, bool>>& info) {
      return std::string(std::get<0>(info.param)) +
             (std::get<1>(info.param) ? "_annexb" : "_lenprefix") +
             (std::get<2>(info.param) ? "_inband" : "_clean");
    });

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
 * The luma a picture keeps through an 8-bit RGB round trip (the compositor's
 * canvas): Y'CbCr (BT.601 limited, chroma bilinear and left-sited) -> RGB,
 * clamped and rounded to 8 bits -> Y'. This is the parity reference of the GPU
 * export (G5): hard-edged saturated pixels leave the RGB cube and clip, which
 * the CPU path's YUV-only rotation never did.
 */
std::vector<double> RgbRoundTripLuma(const VideoFrameView& v) {
  const double kr = 0.299, kb = 0.114, kg = 1 - kr - kb;
  const int cw = (v.width + 1) / 2, ch = (v.height + 1) / 2;
  auto chroma = [&](int cx, int cy, int c) {
    cx = std::clamp(cx, 0, cw - 1);
    cy = std::clamp(cy, 0, ch - 1);
    return static_cast<double>(v.plane[1][cy * v.stride[1] + cx * 2 + c]);
  };
  std::vector<double> out(static_cast<size_t>(v.width) * v.height);
  for (int y = 0; y < v.height; ++y) {
    for (int x = 0; x < v.width; ++x) {
      const double tx = (x + 0.5) * 0.5 + 0.25 - 0.5;
      const double ty = (y + 0.5) * 0.5 - 0.5;
      const int x0 = static_cast<int>(std::floor(tx)), y0 = static_cast<int>(std::floor(ty));
      const double fx = tx - x0, fy = ty - y0;
      double cbcr[2];
      for (int c = 0; c < 2; ++c) {
        const double top = chroma(x0, y0, c) * (1 - fx) + chroma(x0 + 1, y0, c) * fx;
        const double bot = chroma(x0, y0 + 1, c) * (1 - fx) + chroma(x0 + 1, y0 + 1, c) * fx;
        cbcr[c] = (top * (1 - fy) + bot * fy - 128.0) / 224.0;
      }
      const double yy = (v.plane[0][y * v.stride[0] + x] - 16.0) / 219.0;
      const double r = yy + 2 * (1 - kr) * cbcr[1];
      const double b = yy + 2 * (1 - kb) * cbcr[0];
      const double g = (yy - kr * r - kb * b) / kg;
      auto q = [](double c) { return std::round(std::clamp(c, 0.0, 1.0) * 255.0) / 255.0; };
      out[static_cast<size_t>(y) * v.width + x] =
          16.0 + 219.0 * (kr * q(r) + kg * q(g) + kb * q(b));
    }
  }
  return out;
}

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
    opts.audioSource = ExportAudioSource::None;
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
    // The parity reference: the source frame as decoded (coded orientation)
    // through the RGB round trip, rotated upright, box-averaged to the output
    // size (the draw's bilinear filter is a box at 2:1).
    IterateRequest raw = ireq;
    raw.maxSide = 0;
    raw.applyTransform = false;
    auto rawIt = VideoFrameAccess::Iterate(entry->id(), raw);
    ASSERT_TRUE(rawIt.ok()) << rawIt.status.errorMessage;
    std::vector<double> upright;
    int uw = 0;
    int uh = 0;
    std::vector<int> uprightRaw;
    {
      auto f = rawIt.value.Next();
      ASSERT_TRUE(f.ok()) << f.status.errorMessage;
      const VideoFrameView& s = f.value.view();
      const std::vector<double> rt = RgbRoundTripLuma(s);
      // The display rotation of 90: upright (x, y) = coded (W - 1 - y, x).
      uw = s.height;
      uh = s.width;
      upright.resize(static_cast<size_t>(uw) * uh);
      uprightRaw.resize(upright.size());
      for (int y = 0; y < uh; ++y) {
        for (int x = 0; x < uw; ++x) {
          upright[y * uw + x] = rt[x * s.width + (s.width - 1 - y)];
          uprightRaw[y * uw + x] = s.plane[0][x * s.stride[0] + (s.width - 1 - y)];
        }
      }
    }
    rawIt.value = VideoFrameIterator();
    auto it = VideoFrameAccess::Iterate(entry->id(), ireq);
    ASSERT_TRUE(it.ok()) << it.status.errorMessage;
    {
      auto frame = it.value.Next();
      ASSERT_TRUE(frame.ok()) << frame.status.errorMessage;
      const VideoFrameView& v = frame.value.view();
      ASSERT_EQ(v.width, expectW);
      ASSERT_EQ(v.height, expectH);
      ASSERT_EQ(log_.firstLuma.size(), static_cast<size_t>(expectW) * expectH);
      const int fx = uw / v.width;
      const int fy = uh / v.height;
      ASSERT_EQ(fx * v.width, uw);
      ASSERT_EQ(fy * v.height, uh);
      if (fx == 1) {
        // The rotation convention matches libyuv's (CPU) rotation exactly.
        for (int y = 0; y < v.height; ++y) {
          for (int x = 0; x < v.width; ++x) {
            ASSERT_EQ(uprightRaw[y * uw + x], v.plane[0][y * v.stride[0] + x]) << x << "," << y;
          }
        }
      }
      std::vector<double> ref(static_cast<size_t>(v.width) * v.height);
      for (int y = 0; y < v.height; ++y) {
        for (int x = 0; x < v.width; ++x) {
          double acc = 0;
          for (int j = 0; j < fy; ++j) {
            for (int i = 0; i < fx; ++i) acc += upright[(y * fy + j) * uw + x * fx + i];
          }
          ref[y * v.width + x] = std::round(acc / (fx * fy));
        }
      }
      double sum = 0;
      double sumCpu = 0;
      for (int y = 0; y < v.height; ++y) {
        for (int x = 0; x < v.width; ++x) {
          sum += std::abs(ref[y * v.width + x] - log_.firstLuma[y * v.width + x]);
          sumCpu += std::abs(static_cast<int>(v.plane[0][y * v.stride[0] + x]) -
                             static_cast<int>(log_.firstLuma[y * v.width + x]));
        }
      }
      RecordProperty("meanAbsVsCpuRotation", std::to_string(sumCpu / (v.width * v.height)));
      EXPECT_LT(sum / (v.width * v.height), 1.0)
          << "against the RGB round trip of the CPU rotation; against the CPU "
             "rotation itself: "
          << sumCpu / (v.width * v.height);
    }
    unlink(path.c_str());
    VideoRegistry::Instance().Release(entry->id());
  }

  EncoderLog log_;
};

TEST_F(RotatedExportTest, ExportsAtUprightSize) { ExportAndVerify(0, 16, 32); }

TEST_F(RotatedExportTest, MaxSideCapsUprightSize) { ExportAndVerify(16, 8, 16); }

/**
 * E23 on the real export: a canvas, fit and crop on clips with every display
 * rotation (the rotated fixtures are 32x16 coded, 0 / 90 / 180 / 270). Sizes
 * are checked three ways (the size function, the encoder's configuration,
 * the container), the picture against the same clip exported without a canvas
 * (an upright oracle that `RotatedExportTest` pins to libyuv's rotation).
 */
class CanvasExportTest : public RotatedExportTest {
 protected:
  struct Shot {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> luma;
  };

  static std::string Fixture(int rot) {
    return "test/fixtures/videobuffer/h264_rot" + std::to_string(rot) + "_wide.mp4";
  }

  /**
   * framing = [w, h, bg, radius, fit, x, y, zoom, hasCrop] and the canvas
   * colour string (a colour makes the background kind 2).
   */
  static FramingWire Framing(int w, int h, int fit, double bg = 0, const char* color = "",
                             double radius = 0, bool crop = false, double cx = 0.5,
                             double cy = 0.5, double zoom = 1) {
    FramingWire f;
    if (bg == 0 && *color != '\0') bg = 2;
    f.numbers = {double(w), double(h), bg, radius, double(fit), cx, cy, zoom, crop ? 1.0 : 0.0};
    f.canvasColor = color;
    return f;
  }

  static FramingWire Numbers(std::vector<double> n, const char* color = "") {
    FramingWire f;
    f.numbers = std::move(n);
    f.canvasColor = color;
    return f;
  }

  /** Exports `rot`'s fixture; false when the host cannot decode H.264. */
  bool Export(int rot, int maxSide, const FramingWire& framing, Shot* shot,
              int* expectW, int* expectH, bool expectOk = true) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(rot));
    EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
    if (!opened.ok()) return false;
    auto entry = opened.value;
    const std::string path = std::string(::testing::TempDir()) + "sherpa_export_canvas.mp4";
    unlink(path.c_str());
    log_ = EncoderLog{};
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.maxSide = maxSide;
    opts.framing = framing;
    opts.audioSource = ExportAudioSource::None;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    auto st = VideoExportSession::Run(entry->id(), path, "mp4", opts, nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(entry->id());
      return false;
    }
    if (expectOk) {
      EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    }
    if (st.ok && expectW != nullptr) {
      // The size function the API exposes, against the encoder and the container.
      FramingWire sized;
      if (!framing.empty()) {
        sized.numbers.assign(framing.numbers.begin(), framing.numbers.begin() + 4);
        sized.numbers.insert(sized.numbers.end(), {0, 0.5, 0.5, 1, 0});
        sized.canvasColor = framing.canvasColor;
      }
      EXPECT_TRUE(ComputeExportOutputSize(entry->id(), maxSide, sized, expectW, expectH).ok);
      EXPECT_EQ(log_.cfgW, *expectW);
      EXPECT_EQ(log_.cfgH, *expectH);
      for (const auto& sz : log_.frameSizes) {
        EXPECT_EQ(sz.first, *expectW);
        EXPECT_EQ(sz.second, *expectH);
      }
      ProbeContainer(path, "mov", AV_CODEC_ID_H264, *expectW, *expectH);
    }
    shot->w = log_.cfgW;
    shot->h = log_.cfgH;
    shot->luma = log_.firstLuma;
    unlink(path.c_str());
    VideoRegistry::Instance().Release(entry->id());
    return st.ok;
  }

  /** Bilinear luma at texel coordinates (u, v), clamp to edge. */
  static double Luma(const Shot& s, double u, double v) {
    const double tx = u - 0.5;
    const double ty = v - 0.5;
    const int x0 = static_cast<int>(std::floor(tx));
    const int y0 = static_cast<int>(std::floor(ty));
    const double fx = tx - x0;
    const double fy = ty - y0;
    auto at = [&](int x, int y) {
      x = std::clamp(x, 0, s.w - 1);
      y = std::clamp(y, 0, s.h - 1);
      return static_cast<double>(s.luma[static_cast<size_t>(y) * s.w + x]);
    };
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) +
           (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
  }
};

TEST_F(CanvasExportTest, SizesMatchTheSizeFunctionForEveryCanvasPresetAndRotation) {
  struct Canvas {
    int w, h;
  };
  for (int rot : {0, 90, 180, 270}) {
    for (const Canvas& c : {Canvas{36, 64}, Canvas{64, 64}, Canvas{40, 50}, Canvas{64, 36}}) {
      for (int maxSide : {0, 32}) {
        for (int fit : {1, 2}) {
          Shot shot;
          int w = 0;
          int h = 0;
          if (!Export(rot, maxSide, Framing(c.w, c.h, fit), &shot, &w, &h)) {
            GTEST_SKIP() << "host libav has no H.264 decoder";
          }
          const int longest = std::max(c.w, c.h);
          const int expectW = maxSide > 0 && longest > maxSide ? c.w * maxSide / longest : c.w;
          const int expectH = maxSide > 0 && longest > maxSide ? c.h * maxSide / longest : c.h;
          EXPECT_EQ(w, expectW & ~1) << rot << " " << c.w << "x" << c.h << " " << maxSide;
          EXPECT_EQ(h, expectH & ~1) << rot << " " << c.w << "x" << c.h << " " << maxSide;
        }
      }
    }
  }
}

TEST_F(CanvasExportTest, FillAndFitPlaceTheRotatedPictureLikeTheUprightOracle) {
  for (int rot : {0, 90, 180, 270}) {
    Shot up;
    if (!Export(rot, 0, {}, &up, nullptr, nullptr)) GTEST_SKIP() << "no H.264 decoder";
    ASSERT_EQ(up.w, rot == 90 || rot == 270 ? 16 : 32) << rot;
    for (int fit : {1, 2}) {
      for (bool crop : {false, true}) {
        Shot shot;
        int w = 0;
        int h = 0;
        ASSERT_TRUE(Export(rot, 0, Framing(64, 64, fit, 0, "#fff", 0, crop, 0.25, 0.75, 2),
                           &shot, &w, &h));
        ASSERT_EQ(shot.luma.size(), static_cast<size_t>(w) * h);
        const double uw = up.w;
        const double uh = up.h;
        // The window of the picture that is shown (the model, in upright pixels).
        const double zoom = crop ? 2.0 : 1.0;
        const double s = fit == 1 ? std::max(w / uw, h / uh) : std::min(w / uw, h / uh);
        double ww = fit == 1 ? w / s : uw;
        double wh = fit == 1 ? h / s : uh;
        ww /= zoom;
        wh /= zoom;
        const double wx = std::clamp((crop ? 0.25 : 0.5) * uw - ww / 2, 0.0, uw - ww);
        const double wy = std::clamp((crop ? 0.75 : 0.5) * uh - wh / 2, 0.0, uh - wh);
        double sum = 0;
        int n = 0;
        for (int y = 0; y < h; ++y) {
          for (int x = 0; x < w; ++x) {
            double u;
            double v;
            if (fit == 1) {
              u = wx + (x + 0.5) / w * ww;
              v = wy + (y + 0.5) / h * wh;
            } else {
              // Dest: the picture's aspect fitted inside, centred.
              const double dw = std::round(uw * s);
              const double dh = std::round(uh * s);
              const double dx = std::round((w - dw) / 2);
              const double dy = std::round((h - dh) / 2);
              const double px = x + 0.5 - dx;
              const double py = y + 0.5 - dy;
              if (px < 1 || py < 1 || px > dw - 1 || py > dh - 1) continue;  // outside / edge band
              u = wx + px / dw * ww;
              v = wy + py / dh * wh;
            }
            sum += std::abs(Luma(up, u, v) - shot.luma[static_cast<size_t>(y) * w + x]);
            ++n;
          }
        }
        ASSERT_GT(n, 0);
        EXPECT_LT(sum / n, 3.0) << "rot " << rot << (fit == 1 ? " fill" : " fit")
                                << (crop ? " crop" : "");
      }
    }
  }
}

TEST_F(CanvasExportTest, FitLeavesTheBackgroundColourAroundThePicture) {
  for (int rot : {0, 90, 180, 270}) {
    Shot shot;
    int w = 0;
    int h = 0;
    // White background (limited-range luma 235), picture fitted on a square.
    if (!Export(rot, 0, Framing(64, 64, 2, 0, "#ffffff"), &shot, &w, &h)) {
      GTEST_SKIP() << "no H.264 decoder";
    }
    const bool portrait = rot == 90 || rot == 270;
    // Upright 16x32 -> 32x64 at x 16..48; upright 32x16 -> 64x32 at y 16..48.
    int bars = 0;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const bool bar = portrait ? (x < 15 || x >= 49) : (y < 15 || y >= 49);
        if (!bar) continue;
        ++bars;
        EXPECT_NEAR(shot.luma[static_cast<size_t>(y) * w + x], 235, 2) << rot << " " << x << "," << y;
      }
    }
    EXPECT_GT(bars, 64 * 28);
    // The picture is not white.
    double sum = 0;
    for (int y = 20; y < 44; ++y) for (int x = 20; x < 44; ++x) sum += shot.luma[static_cast<size_t>(y) * w + x];
    EXPECT_LT(sum / (24 * 24), 225);
  }
}

TEST_F(CanvasExportTest, FitWithABlurBackgroundFillsTheBarsWithTheBlurredPicture) {
  for (int rot : {0, 90, 180, 270}) {
    Shot sharp;
    Shot blur;
    int w = 0;
    int h = 0;
    if (!Export(rot, 0, Framing(64, 64, 2, 1, "", 6), &blur, &w, &h)) {
      GTEST_SKIP() << "no H.264 decoder";
    }
    ASSERT_TRUE(Export(rot, 0, Framing(64, 64, 2, 0), &sharp, &w, &h));
    const bool portrait = rot == 90 || rot == 270;
    double barSum = 0;
    int bars = 0;
    double maxStep = 0;
    int changed = 0;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const bool bar = portrait ? (x < 15 || x >= 49) : (y < 15 || y >= 49);
        if (!bar) {
          // The picture itself is the same with and without the blur.
          if (x > 18 && x < 46 && y > 18 && y < 46) {
            EXPECT_NEAR(blur.luma[static_cast<size_t>(y) * w + x],
                        sharp.luma[static_cast<size_t>(y) * w + x], 2.5);
          }
          continue;
        }
        ++bars;
        const int v = blur.luma[static_cast<size_t>(y) * w + x];
        barSum += v;
        if (v != 16) ++changed;  // the sharp export's bars are black (luma 16)
        if (x + 1 < w && (portrait ? (x + 1 < 15 || x + 1 >= 49) : true) &&
            (portrait ? (x < 14 || x >= 49) : (y < 15 || y >= 49))) {
          maxStep = std::max<double>(maxStep, std::abs(v - blur.luma[static_cast<size_t>(y) * w + x + 1]));
        }
      }
    }
    EXPECT_GT(changed, bars * 9 / 10) << rot << ": the bars show the blurred picture, not black";
    EXPECT_GT(barSum / bars, 40) << rot;
    EXPECT_LT(maxStep, 40) << rot << ": the blur is smooth";
  }
}

TEST_F(CanvasExportTest, InvalidFramingFailsTheExport) {
  Shot shot;
  int w = 0;
  int h = 0;
  EXPECT_FALSE(Export(90, 0, Numbers({64, 0, 0, 0, 0, 0.5, 0.5, 1, 0}), &shot, &w, &h, false))
      << "one side";
  EXPECT_FALSE(Export(90, 0, Numbers({64, 64, 0, 0}), &shot, &w, &h, false)) << "no piece";
  EXPECT_FALSE(Export(90, 0, Numbers({64, 64, 0, 0, 0, 0.5, 0.5, 0.5, 1}), &shot, &w, &h, false))
      << "zoom";
  EXPECT_FALSE(Export(90, 0, Framing(64, 64, 2, 0, "#ffffff80"), &shot, &w, &h, false))
      << "a canvas colour with alpha";
  EXPECT_FALSE(Export(90, 0, Framing(64, 64, 2, 0, "white"), &shot, &w, &h, false))
      << "a canvas colour outside the grammar";
}

namespace {

/** Per exported frame: mean luma and the memory in use while it is encoded. */
struct FrameAudit {
  std::vector<double> meanLuma;
  /** Output pts of every encoded frame. */
  std::vector<int64_t> pts;
  int64_t peakBudgetBytes = 0;
  int peakCached = 0;
  std::function<int()> cachedCount;
};

class AuditEncoder : public FakeEncoder {
 public:
  explicit AuditEncoder(FrameAudit* audit) : audit_(audit) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    const auto& nv = frame.nv12;
    double sum = 0;
    int n = 0;
    for (int y = nv.height / 8; y < nv.height; y += nv.height / 4) {
      for (int x = nv.width / 8; x < nv.width; x += nv.width / 4) {
        sum += nv.y.data[static_cast<size_t>(y) * nv.y.stride + x];
        ++n;
      }
    }
    audit_->meanLuma.push_back(n > 0 ? sum / n : -1);
    audit_->pts.push_back(frame.ptsUs);
    audit_->peakBudgetBytes = std::max(audit_->peakBudgetBytes,
                                       MemoryBudget::Instance().usedBytes());
    if (audit_->cachedCount) {
      audit_->peakCached = std::max(audit_->peakCached, audit_->cachedCount());
    }
    return FakeEncoder::Encode(frame, out);
  }

 private:
  FrameAudit* audit_;
};

/** Video packet count and covered duration (first pts to last pts + 1 frame). */
void CountVideoPackets(const std::string& path, int* packets,
                       int64_t* durationUs, int64_t* startUs = nullptr) {
  *packets = 0;
  if (startUs) {
    *startUs = 0;
  }
  *durationUs = 0;
  AVFormatContext* fmt = nullptr;
  ASSERT_GE(avformat_open_input(&fmt, path.c_str(), nullptr, nullptr), 0);
  std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> hold(
      fmt, [](AVFormatContext* c) { avformat_close_input(&c); });
  ASSERT_GE(avformat_find_stream_info(fmt, nullptr), 0);
  const int vi =
      av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  ASSERT_GE(vi, 0);
  const AVRational tb = fmt->streams[vi]->time_base;
  int64_t minPts = INT64_MAX;
  int64_t maxEnd = INT64_MIN;
  AVPacket* pkt = av_packet_alloc();
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == vi) {
      ++*packets;
      if (pkt->pts != AV_NOPTS_VALUE) {
        minPts = std::min<int64_t>(minPts, pkt->pts);
        maxEnd = std::max<int64_t>(maxEnd, pkt->pts + pkt->duration);
      }
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  if (maxEnd > minPts) {
    *durationUs = av_rescale_q(maxEnd - minPts, tb, AVRational{1, 1000000});
  }
  if (startUs && minPts != INT64_MAX) {
    *startUs = av_rescale_q(minPts, tb, AVRational{1, 1000000});
  }
}

constexpr int kLongClipFrames = 150;
constexpr int kLongClipW = 1280;
constexpr int kLongClipH = 720;
const char* const kLongClip = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";

int64_t LongClipFrameBytes() {
  return static_cast<int64_t>(AlignUp(kLongClipW)) * kLongClipH +
         static_cast<int64_t>(AlignUp(kLongClipW)) * (kLongClipH / 2);
}

struct LongExportCase {
  const char* name;
  int64_t budgetBytes;
  int maxSide;
  /** False when the budget is below the decoder's look-ahead window. */
  bool expectSingleDecode;
};

}  // namespace

/**
 * Real FFmpeg decode of a 5 s 1280x720 clip with B-frames, exported end to
 * end. Long enough that the decoded-frame cache must evict while exporting.
 */
class ClipExportFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new AuditEncoder(&audit_));
    });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
    MemoryBudget::Instance().ResetUsedForTest();
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  FrameAudit audit_;
};

class LongClipExportTest : public ClipExportFixture,
                           public ::testing::WithParamInterface<LongExportCase> {
 protected:
  /** Exports `entry` and checks every frame, the output and the memory. */
  void ExportAndVerify(const std::shared_ptr<OfflineVideoEntry>& entry,
                       const LongExportCase& c, const std::string& tag,
                       int startFrame = 0) {
    audit_ = FrameAudit{};
    audit_.cachedCount = [entry]() { return entry->cache()->cachedCount(); };
    const int insertsBefore = entry->cache()->decodeInserts();
    const std::string path = std::string(::testing::TempDir()) +
                             "sherpa_export_long_" + tag + ".mp4";
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.maxSide = c.maxSide;
    opts.audioSource = ExportAudioSource::None;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    // Sample times are rounded to whole microseconds; round up so the range
    // starts at `startFrame`, not at the frame before it.
    opts.fromUs = (static_cast<int64_t>(startFrame) * 1000000 + 29) / 30;
    const int frames = kLongClipFrames - startFrame;
    auto st =
        VideoExportSession::Run(entry->id(), path, "mp4", opts, nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
    }
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    exportReport_ = opts.report;

    // Every source frame in range is exported once, in presentation order.
    ASSERT_EQ(static_cast<int>(audit_.meanLuma.size()), frames)
        << "first luma " << (audit_.meanLuma.empty() ? -1 : audit_.meanLuma[0])
        << " last luma "
        << (audit_.meanLuma.empty() ? -1 : audit_.meanLuma.back());
    for (int i = 0; i < frames; ++i) {
      const double expected = 16 + ((startFrame + i) * 7) % 220;
      EXPECT_NEAR(audit_.meanLuma[static_cast<size_t>(i)], expected, 4.0)
          << "frame " << i;
    }
    int packets = 0;
    int64_t durationUs = 0;
    CountVideoPackets(path, &packets, &durationUs);
    EXPECT_EQ(packets, frames);
    EXPECT_NEAR(static_cast<double>(durationUs), frames * 1'000'000.0 / 30,
                40'000.0);

    RecordProperty(tag + "_peakCachedFrames", audit_.peakCached);
    RecordProperty(tag + "_peakBudgetBytes",
                   std::to_string(audit_.peakBudgetBytes));
    RecordProperty(tag + "_decodeInserts",
                   entry->cache()->decodeInserts() - insertsBefore);
    // Memory follows the decode window, not the clip length.
    EXPECT_LE(audit_.peakBudgetBytes, MemoryBudget::Instance().limitBytes());
    EXPECT_LE(audit_.peakBudgetBytes, 24 * LongClipFrameBytes());
    EXPECT_LE(audit_.peakCached, 24);
    // The GPU export decodes with its own session: the CPU frame cache stays
    // untouched, and one forward pass decodes each frame once (a mid-GOP start
    // also decodes the frames before it in its GOP).
    EXPECT_EQ(entry->cache()->decodeInserts() - insertsBefore, 0);
    if (c.expectSingleDecode) {
      const int64_t lead = startFrame - entry->timeline()->KeyframeAtOrBefore(startFrame);
      EXPECT_EQ(exportReport_.decodedFrames - lead, frames);
      EXPECT_EQ(exportReport_.decoderSeeks, 1) << "one keyframe seek to start";
    }
    unlink(path.c_str());
  }

  ExportReport exportReport_;
};

TEST_P(LongClipExportTest, ExportsEveryFrameInOrder) {
  const LongExportCase c = GetParam();
  MemoryBudget::Instance().SetLimitBytes(c.budgetBytes);
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  ExportAndVerify(opened.value, c, c.name);
  VideoRegistry::Instance().Release(opened.value->id());
}

// 10-bit HEVC (Main10) exports end to end: the bundled decoder narrows it to
// 8-bit NV12, so every frame reaches the encoder with the right luma.
TEST_F(ClipExportFixture, Main10ClipExportsEveryFrameInOrder) {
  const char* path10 = "test/fixtures/videobuffer/hevc_main10.mp4";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(path10);
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string out =
      std::string(::testing::TempDir()) + "sherpa_export_main10.mp4";
  unlink(out.c_str());
  VideoExportOptions opts;
  opts.bitrate = 500000;
  opts.audioSource = ExportAudioSource::None;
  opts.decodePolicy = sherpa_onnx::codec::Policy::PreferHardware;
  audit_ = FrameAudit{};
  auto st = VideoExportSession::Run(opened.value->id(), out, "mp4", opts, nullptr,
                                    nullptr);
  if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
    GTEST_SKIP() << "host libav has no HEVC decoder: " << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(audit_.meanLuma.size(), 15u);
  for (int i = 0; i < 15; ++i) {
    EXPECT_NEAR(audit_.meanLuma[static_cast<size_t>(i)], 16 + (i * 7) % 220, 3.0)
        << "frame " << i;
  }
  int packets = 0;
  int64_t durationUs = 0;
  CountVideoPackets(out, &packets, &durationUs);
  EXPECT_EQ(packets, 15);
  unlink(out.c_str());
  VideoRegistry::Instance().Release(opened.value->id());
}

// The decoded-frame budget is shared by all open buffers. An export must not
// leave its buffer's cache full, or a second open buffer cannot decode.
TEST_P(LongClipExportTest, SecondOpenBufferExports) {
  const LongExportCase c = GetParam();
  MemoryBudget::Instance().SetLimitBytes(c.budgetBytes);
  auto a = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(a.ok()) << a.status.errorMessage;
  auto b = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(b.ok()) << b.status.errorMessage;
  ExportAndVerify(a.value, c, std::string(c.name) + "_a");
  ExportAndVerify(b.value, c, std::string(c.name) + "_b");
  VideoRegistry::Instance().Release(a.value->id());
  VideoRegistry::Instance().Release(b.value->id());
}

// A range that starts mid-GOP decodes from the keyframe. The frames before
// the start are not handed out, so they must not stay in the cache either.
TEST_P(LongClipExportTest, MidGopStartLeavesNoFramesBehind) {
  const LongExportCase c = GetParam();
  MemoryBudget::Instance().SetLimitBytes(c.budgetBytes);
  auto a = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(a.ok()) << a.status.errorMessage;
  auto b = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(b.ok()) << b.status.errorMessage;
  ExportAndVerify(a.value, c, std::string(c.name) + "_trim_a", 50);
  EXPECT_EQ(a.value->cache()->cachedCount(), 0);
  ExportAndVerify(b.value, c, std::string(c.name) + "_trim_b", 50);
  EXPECT_EQ(b.value->cache()->cachedCount(), 0);
  VideoRegistry::Instance().Release(a.value->id());
  VideoRegistry::Instance().Release(b.value->id());
}

INSTANTIATE_TEST_SUITE_P(
    Budgets, LongClipExportTest,
    ::testing::Values(
        LongExportCase{"high_full", MemoryBudget::DefaultDecodedLimit(
                                        VideoRamClass::High),
                       0, true},
        LongExportCase{"low_full",
                       MemoryBudget::DefaultDecodedLimit(VideoRamClass::Low), 0,
                       true},
        LongExportCase{"mid_640",
                       MemoryBudget::DefaultDecodedLimit(VideoRamClass::Mid),
                       640, true},
        LongExportCase{"tight_full", 8LL * 1024 * 1024, 0, true},
        // Below the decoder's look-ahead window: frames ahead of the export
        // are dropped and decoded again, but the export still completes.
        LongExportCase{"below_window", 3 * LongClipFrameBytes(), 0, false}),
    [](const ::testing::TestParamInfo<LongExportCase>& info) {
      return std::string(info.param.name);
    });


/**
 * Range rule of exportVideo: a source frame belongs to [fromUs, toUs) when
 * its midpoint (pts + frame duration / 2) does. Segments that share a boundary
 * therefore hold every frame exactly once, and the frame count is the range
 * length rounded to whole frames. The clip has 150 frames at 30 fps; frame i
 * has pts round(i * 1e6 / 30) and luma 16 + (i * 7) % 220.
 */
class RangeExportTest : public ClipExportFixture {
 protected:
  struct Out {
    std::vector<double> luma;
    int packets = 0;
    int64_t durationUs = 0;
    int64_t startUs = 0;
  };

  Out Export(int64_t fromUs, int64_t toUs) {
    MemoryBudget::Instance().SetLimitBytes(
        MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
    EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
    Out out;
    if (!opened.ok()) {
      return out;
    }
    audit_ = FrameAudit{};
    const std::string path =
        std::string(::testing::TempDir()) + "sherpa_export_range.mp4";
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.audioSource = ExportAudioSource::None;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.fromUs = fromUs;
    opts.toUs = toUs;
    auto st = VideoExportSession::Run(opened.value->id(), path, "mp4", opts,
                                      nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      skip_ = true;
    } else {
      EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
      out.luma = audit_.meanLuma;
      CountVideoPackets(path, &out.packets, &out.durationUs, &out.startUs);
    }
    unlink(path.c_str());
    VideoRegistry::Instance().Release(opened.value->id());
    return out;
  }

  /** Frames [first, first + count) in order, as many packets, and the span. */
  void ExpectFrames(const Out& o, int first, int count) {
    ASSERT_EQ(static_cast<int>(o.luma.size()), count);
    EXPECT_EQ(o.packets, count);
    // The output starts at time 0, where an audio track would start too.
    EXPECT_EQ(o.startUs, 0);
    EXPECT_NEAR(static_cast<double>(o.durationUs), count * 1'000'000.0 / 30,
                40'000.0);
    for (int i = 0; i < count; ++i) {
      EXPECT_NEAR(o.luma[static_cast<size_t>(i)],
                  16 + ((first + i) * 7) % 220, 4.0)
          << "frame " << first + i;
    }
  }

  bool skip_ = false;
};

// Frame 30 starts at 1 s, frame 60 at 2 s.
TEST_F(RangeExportTest, FromOnFrameBoundary) {
  auto o = Export(1'000'000, -1);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 30, 120);
}

TEST_F(RangeExportTest, FromInsideFrameFirstHalfKeepsThatFrame) {
  auto o = Export(1'010'000, -1);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 30, 120);
}

TEST_F(RangeExportTest, FromInsideFrameSecondHalfStartsAtNextFrame) {
  auto o = Export(1'025'000, -1);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 31, 119);
}

TEST_F(RangeExportTest, ToOnFrameBoundaryExcludesThatFrame) {
  auto o = Export(0, 2'000'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 0, 60);
}

TEST_F(RangeExportTest, ToInsideFrame) {
  auto first = Export(0, 2'010'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(first, 0, 60);
  auto second = Export(0, 2'025'000);
  ExpectFrames(second, 0, 61);
}

TEST_F(RangeExportTest, ToPastTheEndKeepsEveryFrame) {
  auto o = Export(4'000'000, 60'000'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 120, 30);
}

TEST_F(RangeExportTest, TwoSegmentsTileTheClip) {
  auto a = Export(500'000, 1'500'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  auto b = Export(1'500'000, 2'500'000);
  ExpectFrames(a, 15, 30);
  ExpectFrames(b, 45, 30);
  // A boundary inside a frame gives that frame to exactly one segment.
  auto c = Export(0, 1'510'000);
  auto d = Export(1'510'000, -1);
  ExpectFrames(c, 0, 45);
  ExpectFrames(d, 45, 105);
}

TEST_F(RangeExportTest, SegmentShorterThanOneFrameKeepsTheCoveringFrame) {
  auto o = Export(1'005'000, 1'009'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 30, 1);
  auto p = Export(1'020'000, 1'024'000);
  ExpectFrames(p, 30, 1);
}

/**
 * Segments follow the range rule piece by piece: each keeps the frames whose
 * midpoint lies in its range, lasts from its first kept frame to the end of
 * its last one on the output, and the next piece starts there. Same clip as
 * RangeExportTest (frame i: pts round(i * 1e6 / 30), luma 16 + (i * 7) % 220).
 */
class SegmentExportTest : public ClipExportFixture {
 protected:
  /** One output piece: source frames [first, first + count), or black. */
  struct Piece {
    int first;
    int count;
    bool black = false;
  };

  static int64_t FramePts(int i) {
    return (static_cast<int64_t>(i) * 1000000 + 15) / 30;
  }

  /** Exports `segments` and checks every frame, its output pts and the file. */
  void ExportAndExpect(const std::vector<ExportRange>& segments,
                       const std::vector<Piece>& pieces,
                       int64_t budgetBytes =
                           MemoryBudget::DefaultDecodedLimit(VideoRamClass::High)) {
    MemoryBudget::Instance().SetLimitBytes(budgetBytes);
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    audit_ = FrameAudit{};
    const std::string path =
        std::string(::testing::TempDir()) + "sherpa_export_segments.mp4";
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.audioSource = ExportAudioSource::None;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.segments = segments;
    auto st = VideoExportSession::Run(opened.value->id(), path, "mp4", opts,
                                      nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(opened.value->id());
      GTEST_SKIP() << "no host H.264 decoder";
    }
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

    // Expected luma and output pts per frame; pieces laid back to back.
    std::vector<double> luma;
    std::vector<int64_t> pts;
    int64_t outStart = 0;
    for (const Piece& p : pieces) {
      for (int k = 0; k < p.count; ++k) {
        if (p.black) {
          luma.push_back(16);
          pts.push_back(outStart + FramePts(k));
        } else {
          luma.push_back(16 + ((p.first + k) * 7) % 220);
          pts.push_back(outStart + FramePts(p.first + k) - FramePts(p.first));
        }
      }
      outStart += p.black ? FramePts(p.count)
                          : FramePts(p.first + p.count) - FramePts(p.first);
    }
    ASSERT_EQ(audit_.meanLuma.size(), luma.size());
    ASSERT_EQ(audit_.pts.size(), pts.size());
    for (size_t i = 0; i < luma.size(); ++i) {
      EXPECT_NEAR(audit_.meanLuma[i], luma[i], 4.0) << "output frame " << i;
      EXPECT_EQ(audit_.pts[i], pts[i]) << "output frame " << i;
    }
    int packets = 0;
    int64_t durationUs = 0;
    int64_t startUs = -1;
    CountVideoPackets(path, &packets, &durationUs, &startUs);
    EXPECT_EQ(packets, static_cast<int>(luma.size()));
    EXPECT_EQ(startUs, 0);
    // The file is as long as its frames (the last packet lasts one frame).
    EXPECT_NEAR(static_cast<double>(durationUs), static_cast<double>(outStart),
                1'000.0);
    unlink(path.c_str());
    VideoRegistry::Instance().Release(opened.value->id());
  }
};

// Frame 30 starts at 1 s; its midpoint is 1.0167 s.
TEST_F(SegmentExportTest, SeamInsideAFrameGivesItToOnePiece) {
  // Seam in the first half of frame 30: frame 30 goes to the second piece.
  ExportAndExpect({{0, 1'010'000}, {1'010'000, 2'000'000}},
                  {{0, 30}, {30, 30}});
  // Seam in the second half: frame 30 stays with the first piece.
  ExportAndExpect({{0, 1'025'000}, {1'025'000, 2'000'000}},
                  {{0, 31}, {31, 29}});
}

TEST_F(SegmentExportTest, ReorderedSeamInsideAFrameKeepsEachFrameOnce) {
  // Played back in reverse order: the seam frame is in the first piece only,
  // and the second piece starts where the first one's last frame ends (1 s).
  ExportAndExpect({{1'010'000, 2'000'000}, {0, 1'010'000}},
                  {{30, 30}, {0, 30}});
}

TEST_F(SegmentExportTest, ThreeReorderedPiecesWithABlank) {
  // [3.01, 3.52): frames 90..105 (105's midpoint 3.5167 s is inside).
  // 0.26 s blank: 8 frames at 30 fps (frame 7's midpoint 0.25 s is inside).
  // [0.49, 1.01): frames 15..29 (14's midpoint 0.4833 s is before 0.49 s).
  // [2.0, 2.04): frame 60 only, a whole frame on the output.
  ExportAndExpect({{3'010'000, 3'520'000},
                   ExportRange::Blank(260'000),
                   {490'000, 1'010'000},
                   {2'000'000, 2'040'000}},
                  {{90, 16}, {0, 8, true}, {15, 15}, {60, 1}});
}

TEST_F(SegmentExportTest, OneFramePieceBetweenLongerPieces) {
  // [1.005, 1.009) holds no midpoint: it keeps frame 30, which covers its
  // start, for one whole frame; the next piece starts after it.
  ExportAndExpect({{0, 500'000}, {1'005'000, 1'009'000}, {2'000'000, 2'500'000}},
                  {{0, 15}, {30, 1}, {60, 15}});
}

TEST_F(SegmentExportTest, SubFramePieceRepeatsTheFrameJustExported) {
  // [0.5, 1.02) ends with frame 30; the next piece is that frame again. The
  // export reads frames once (not cached), so it is decoded again.
  ExportAndExpect({{500'000, 1'020'000}, {1'005'000, 1'009'000}},
                  {{15, 16}, {30, 1}});
}

// Reordered, repeated and sub-frame pieces under budgets that make the
// decoded-frame cache evict while exporting (one below the look-ahead window).
TEST_F(SegmentExportTest, ReorderedPiecesUnderTightBudgets) {
  for (const int64_t budget : {8LL * 1024 * 1024, 3 * LongClipFrameBytes()}) {
    SCOPED_TRACE(budget);
    ExportAndExpect({{3'010'000, 3'520'000},
                     {490'000, 1'010'000},
                     {3'010'000, 3'520'000},
                     {3'505'000, 3'510'000},
                     ExportRange::Blank(100'000),
                     {4'500'000, 60'000'000}},
                    {{90, 16}, {15, 15}, {90, 16}, {105, 1}, {0, 3, true},
                     {135, 15}},
                    budget);
  }
}

namespace {

/**
 * Withholds the codec config the way an Android hardware encoder does: it is
 * only available once `depth` frames went in, or after end of stream when the
 * clip is shorter. `Base` is any FakeEncoder.
 */
template <class Base>
class LateConfigEncoder : public Base {
 public:
  template <class... A>
  explicit LateConfigEncoder(int depth, A&&... a)
      : Base(std::forward<A>(a)...), depth_(depth) {}
  // Like the hardware encoder, it also holds its packets back until then.
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    ++fed_;
    auto st = Base::Encode(frame, &held_);
    if (st.ok && fed_ >= depth_) Release(out);
    return st;
  }
  Status Flush(std::vector<EncodedPacket>* out) override {
    flushed_ = true;
    auto st = Base::Flush(&held_);
    Release(out);
    return st;
  }
  std::vector<uint8_t> CodecConfig() const override {
    return (flushed_ || fed_ >= depth_) ? Base::CodecConfig()
                                        : std::vector<uint8_t>();
  }

 private:
  void Release(std::vector<EncodedPacket>* out) {
    for (auto& p : held_) out->push_back(std::move(p));
    held_.clear();
  }
  int depth_;
  int fed_ = 0;
  bool flushed_ = false;
  std::vector<EncodedPacket> held_;
};

constexpr int kNeverBeforeFlush = 1 << 30;

}  // namespace

// An encoder that only reports its parameter sets after end of stream must not
// fail a clip shorter than its pipeline.
class LateConfigExportTest : public ExportSessionTest,
                             public ::testing::WithParamInterface<int> {
 protected:
  int Frames() const { return GetParam(); }

  void RunFake(const char* format, VideoCodec codec) {
    RegisterEncoderFactory([]() -> std::unique_ptr<EncoderBackend> {
      return std::make_unique<LateConfigEncoder<FakeEncoder>>(kNeverBeforeFlush);
    });
    RegisterFakeEncoderProvidersForTest();
    auto e = MakeClip(Frames());
    ASSERT_NE(e, nullptr);
    const std::string path = std::string(::testing::TempDir()) +
                             "sherpa_export_late." + format;
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.codec = codec;
    opts.bitrate = 200000;
    opts.audioSource = ExportAudioSource::None;
    auto st =
        VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    VideoRegistry::Instance().Release(e->id());
    int packets = 0;
    int64_t durationUs = 0;
    CountVideoPackets(path, &packets, &durationUs);
    EXPECT_EQ(packets, Frames());
    unlink(path.c_str());
  }
};

TEST_P(LateConfigExportTest, H264ConfigAfterEndOfStream) {
  RunFake("mp4", VideoCodec::H264);
}

// VP9 has no codec config (libvpx): the session must not wait for one, and
// the encoder's lagged frames still arrive on flush.
TEST_P(LateConfigExportTest, Vp9HasNoConfigAndStillExports) {
  if (!HostFfmpegHasSoftwareVp9Encoder()) {
    GTEST_SKIP() << "FFmpeg in use has no software VP9 encoder (no libvpx)";
  }
  RegisterBundledVideoSwEncoders();
  auto e = MakeClip(Frames());
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_late_vp9.webm";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Vp9;
  opts.bitrate = 200000;
  opts.audioSource = ExportAudioSource::None;
  opts.encodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st = VideoExportSession::Run(e->id(), path, "webm", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  VideoRegistry::Instance().Release(e->id());
  int packets = 0;
  int64_t durationUs = 0;
  CountVideoPackets(path, &packets, &durationUs);
  EXPECT_EQ(packets, Frames());
  unlink(path.c_str());
}

TEST_P(LateConfigExportTest, HevcConfigAfterEndOfStream) {
  RegisterBundledVideoSwDecoders();
  if (!std::ifstream("test/fixtures/videobuffer/hevc_basic.mp4").good()) {
    GTEST_SKIP() << "missing hevc_basic.mp4";
  }
  RegisterEncoderFactory([]() {
    return std::unique_ptr<EncoderBackend>(new AnnexBHevcReplayEncoder(true));
  });
  RegisterFakeEncoderProvidersForTest();
  auto e = MakeClip(Frames());
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_late_hevc.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Hevc;
  opts.bitrate = 200000;
  opts.audioSource = ExportAudioSource::None;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  VideoRegistry::Instance().Release(e->id());
  // Samples keep the framing of the extradata (Annex-B config -> data kept).
  int packets = 0;
  int64_t durationUs = 0;
  CountVideoPackets(path, &packets, &durationUs);
  EXPECT_EQ(packets, Frames());
  auto r = OfflineVideoEntry::OpenFile(path, "/tmp");
  ASSERT_TRUE(r.ok()) << r.status.errorMessage;
  VideoPacketReader reader(r.value);
  ASSERT_TRUE(reader.SeekToKeyframe(0).ok);
  size_t bytes = 0;
  for (;;) {
    auto pkt = reader.Next(0);
    if (!pkt.ok()) break;
    bytes += pkt.value.payload.size();
  }
  EXPECT_GT(bytes, static_cast<size_t>(Frames()) * 8) << "samples were emptied";
  unlink(path.c_str());
}

INSTANTIATE_TEST_SUITE_P(ShortClips, LateConfigExportTest,
                         ::testing::Values(1, 3),
                         [](const ::testing::TestParamInfo<int>& info) {
                           return std::to_string(info.param) + "frames";
                         });

// Real decode, range of one frame, config only after end of stream.
TEST_F(RangeExportTest, OneFrameRangeWithConfigAfterEndOfStream) {
  RegisterEncoderFactory([this]() {
    return std::unique_ptr<EncoderBackend>(
        new LateConfigEncoder<AuditEncoder>(kNeverBeforeFlush, &audit_));
  });
  RegisterFakeEncoderProvidersForTest();
  auto o = Export(4'000'000, 4'010'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 120, 1);
}

// A hardware encoder with a pipeline depth: the config shows up mid-export and
// the result is the same as for an encoder that has it from the start.
TEST_F(RangeExportTest, ConfigAfterPipelineDepthKeepsEveryFrame) {
  RegisterEncoderFactory([this]() {
    return std::unique_ptr<EncoderBackend>(
        new LateConfigEncoder<AuditEncoder>(5, &audit_));
  });
  RegisterFakeEncoderProvidersForTest();
  auto o = Export(1'000'000, 3'000'000);
  if (skip_) GTEST_SKIP() << "no host H.264 decoder";
  ExpectFrames(o, 30, 60);
}

// An encoder that never delivers a config must not make the export buffer the
// whole clip: it fails once the bounded wait is used up.
TEST_F(RangeExportTest, NoConfigOnALongClipFailsInsteadOfBuffering) {
  RegisterEncoderFactory([this]() {
    return std::unique_ptr<EncoderBackend>(
        new LateConfigEncoder<AuditEncoder>(kNeverBeforeFlush, &audit_));
  });
  RegisterFakeEncoderProvidersForTest();
  MemoryBudget::Instance().SetLimitBytes(
      MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(kLongClip);
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_noconfig.mp4";
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st = VideoExportSession::Run(opened.value->id(), path, "mp4", opts,
                                    nullptr, nullptr);
  if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
    GTEST_SKIP() << "no host H.264 decoder";
  }
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncodeFailed);
  EXPECT_LE(audit_.meanLuma.size(), 61u);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(opened.value->id());
}

#endif

// ---------------------------------------------------------------------------
// Colour description of an export.
//
// The pixels of an export leave the pipeline with the source's matrix,
// transfer and range, so the output must say what the source said, and say
// nothing where the source said nothing.
// ---------------------------------------------------------------------------

TEST(ExportColorDescription, KeepsTheSourceFieldByFieldAndInventsNothing) {
  VideoTrackInfo src;
  EXPECT_FALSE(ExportColorDescription(src, ColorRange::Limited).any())
      << "an untagged source must stay untagged, whatever its size";
  EXPECT_FALSE(ExportColorDescription(src, ColorRange::Full).any())
      << "even where the decoder reports a range";
  src.codedHeight = 1080;
  EXPECT_FALSE(ExportColorDescription(src, ColorRange::Limited).any());

  src.color = {1, 1, 1, 1};
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Limited), src.color);
  src.color = {9, 18, 9, 2};  // BT.2020, HLG, full range
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Full), src.color);
  src.color = {2, 2, 6, 0};  // only the matrix known
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Limited), src.color);
}

TEST(ExportColorDescription, RangeIsTheRangeTheDecoderDelivers) {
  VideoTrackInfo src;
  src.color = {1, 1, 1, 2};  // BT.709, tagged full
  ColorDescription c = ExportColorDescription(src, ColorRange::Limited);
  EXPECT_EQ(c.range, 1) << "a decoder that rescales to video range";
  EXPECT_EQ(c.matrix, 1);
  EXPECT_EQ(c.transfer, 1);
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Full).range, 2);

  src.color = {1, 1, 1, 1};  // tagged limited, decoder reports full
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Full).range, 2)
      << "the pixels are what the decoder says, not what the stream says";
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Limited).range, 1);
}

TEST(ExportColorDescription, DropsAnHdrCurveADecoderMayNotKeep) {
  VideoTrackInfo src;
  src.color = {9, 18, 9, 1};  // HLG
  src.bitDepth = 8;
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Limited, false), src.color);
  src.bitDepth = 10;
  const ColorDescription hdr =
      ExportColorDescription(src, ColorRange::Limited, false);
  EXPECT_EQ(hdr.transfer, 2) << "10-bit through VideoToolbox: curve not proven";
  EXPECT_EQ(hdr.primaries, 9);
  EXPECT_EQ(hdr.matrix, 9);
  EXPECT_EQ(ExportColorDescription(src, ColorRange::Limited, true), src.color)
      << "FFmpeg decode keeps the curve";
}

TEST(ExportColorDescription, DecoderBackendsDeclareWhatTheyDeliver) {
  FakeDecoderBackend passthrough;
  VideoTrackInfo t;
  t.range = ColorRange::Full;
  EXPECT_EQ(passthrough.OutputRange(t), ColorRange::Full);
  EXPECT_TRUE(passthrough.KeepsHdrTransfer(t));
}

TEST(ExportColorDescription, MediaCodecKeysCoverTheCommonDescriptions) {
  EXPECT_EQ(MediaCodecColorStandard({1, 1, 1, 1}), 1);   // BT.709
  EXPECT_EQ(MediaCodecColorStandard({5, 6, 5, 1}), 2);   // BT.601 PAL
  EXPECT_EQ(MediaCodecColorStandard({6, 6, 6, 1}), 4);   // BT.601 NTSC
  EXPECT_EQ(MediaCodecColorStandard({9, 16, 9, 1}), 6);  // BT.2020
  EXPECT_EQ(MediaCodecColorStandard({2, 2, 2, 0}), 0);
  EXPECT_EQ(MediaCodecColorTransfer({1, 1, 1, 1}), 3);   // SDR video
  EXPECT_EQ(MediaCodecColorTransfer({9, 16, 9, 1}), 6);  // PQ
  EXPECT_EQ(MediaCodecColorTransfer({9, 18, 9, 1}), 7);  // HLG
  EXPECT_EQ(MediaCodecColorTransfer({2, 2, 2, 0}), 0);
  EXPECT_EQ(MediaCodecColorRange({2, 2, 2, 1}), 2);      // limited
  EXPECT_EQ(MediaCodecColorRange({2, 2, 2, 2}), 1);      // full
  EXPECT_EQ(MediaCodecColorRange({2, 2, 2, 0}), 0);
}

// MediaCodec's colour standards are (primaries, matrix) pairs and an encoder
// writes the whole pair into the stream, so a key must not add a field the
// source never declared. ColorDescription is {primaries, transfer, matrix,
// range}.
TEST(ExportColorDescription, StandardIsSetOnlyWhereThePairIsWhatTheSourceSaid) {
  EXPECT_EQ(MediaCodecColorStandard({1, 1, 1, 1}), 1);
  EXPECT_EQ(MediaCodecColorStandard({5, 1, 5, 1}), 2);
  EXPECT_EQ(MediaCodecColorStandard({5, 1, 6, 1}), 2) << "PAL: 601 matrix";
  EXPECT_EQ(MediaCodecColorStandard({6, 1, 6, 1}), 4);
  EXPECT_EQ(MediaCodecColorStandard({6, 1, 5, 1}), 4) << "NTSC: 601 matrix";
  EXPECT_EQ(MediaCodecColorStandard({9, 16, 9, 1}), 6);
}

TEST(ExportColorDescription, StandardIsNotSetForAMatrixAloneOrPrimariesAlone) {
  // The bug: a matrix-only source got matching primaries written into its VUI.
  EXPECT_EQ(MediaCodecColorStandard({2, 2, 1, 1}), 0) << "bt709 matrix only";
  EXPECT_EQ(MediaCodecColorStandard({2, 2, 6, 1}), 0) << "601 matrix only";
  EXPECT_EQ(MediaCodecColorStandard({2, 2, 5, 1}), 0);
  EXPECT_EQ(MediaCodecColorStandard({2, 2, 9, 1}), 0) << "bt2020 matrix only";
  // The other way round: primaries without a matrix would make one up.
  EXPECT_EQ(MediaCodecColorStandard({1, 1, 2, 1}), 0) << "bt709 primaries only";
  EXPECT_EQ(MediaCodecColorStandard({6, 1, 2, 1}), 0);
  EXPECT_EQ(MediaCodecColorStandard({9, 16, 2, 1}), 0);
  // Transfer and range do not choose a standard.
  EXPECT_EQ(MediaCodecColorStandard({2, 16, 2, 2}), 0);
}

TEST(ExportColorDescription, StandardIsNotSetWhenPrimariesAndMatrixDisagree) {
  // A pair would contradict one of the two declared fields.
  EXPECT_EQ(MediaCodecColorStandard({1, 1, 6, 1}), 0) << "709 primaries, 601";
  EXPECT_EQ(MediaCodecColorStandard({9, 16, 1, 1}), 0) << "2020 primaries, 709";
  EXPECT_EQ(MediaCodecColorStandard({6, 1, 9, 1}), 0) << "NTSC primaries, 2020";
  EXPECT_EQ(MediaCodecColorStandard({5, 1, 1, 1}), 0) << "PAL primaries, 709";
}

TEST(ExportColorDescription, StandardIsNotSetForValuesWithoutAPublicKey) {
  EXPECT_EQ(MediaCodecColorStandard({9, 16, 10, 1}), 0) << "BT.2020 constant";
  EXPECT_EQ(MediaCodecColorStandard({1, 1, 7, 1}), 0) << "SMPTE 240M";
  EXPECT_EQ(MediaCodecColorStandard({4, 1, 4, 1}), 0) << "BT.470M";
}

#ifdef HAVE_FFMPEG

namespace {

struct ColorCase {
  const char* name;
  ColorDescription color;
  /**
   * What the export writes: every field, also where the source said nothing
   * (the matrix the pixels were read with, inferred from the size for the
   * 64x48 test clip: BT.601; the primaries and curve that pair with it; the
   * range the decoder delivered).
   */
  ColorDescription expected;
};

ColorDescription ProbedColor(const std::string& path) {
  ColorDescription out;
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    av_log_set_level(prevLog);
    ADD_FAILURE() << "open " << path;
    return out;
  }
  avformat_find_stream_info(fmt, nullptr);
  av_log_set_level(prevLog);
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    const AVCodecParameters* par = fmt->streams[i]->codecpar;
    if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
      out.primaries = par->color_primaries;
      out.transfer = par->color_trc;
      out.matrix = par->color_space;
      out.range = par->color_range;
    }
  }
  avformat_close_input(&fmt);
  return out;
}

/** Colour fields the VP9 decoder reads from the bitstream of the first
 *  packet (a bare context: nothing is copied over from the container). */
bool BitstreamColor(const std::string& path, int* matrix, int* range) {
  AVFormatContext* fmt = nullptr;
  const int prevLog = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    av_log_set_level(prevLog);
    return false;
  }
  avformat_find_stream_info(fmt, nullptr);
  av_log_set_level(prevLog);
  bool ok = false;
  const AVCodec* dec = avcodec_find_decoder(AV_CODEC_ID_VP9);
  AVCodecContext* ctx = dec ? avcodec_alloc_context3(dec) : nullptr;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* fr = av_frame_alloc();
  if (ctx && avcodec_open2(ctx, dec, nullptr) >= 0) {
    while (!ok && av_read_frame(fmt, pkt) >= 0) {
      if (fmt->streams[pkt->stream_index]->codecpar->codec_type ==
              AVMEDIA_TYPE_VIDEO &&
          avcodec_send_packet(ctx, pkt) >= 0 &&
          avcodec_receive_frame(ctx, fr) >= 0) {
        *matrix = fr->colorspace;
        *range = fr->color_range;
        ok = true;
      }
      av_packet_unref(pkt);
    }
  }
  av_frame_free(&fr);
  av_packet_free(&pkt);
  avcodec_free_context(&ctx);
  avformat_close_input(&fmt);
  return ok;
}

}  // namespace

class ExportColorTest
    : public ExportSessionTest,
      public ::testing::WithParamInterface<std::tuple<ExportFormatCase, ColorCase>> {
 protected:
  std::shared_ptr<OfflineVideoEntry> MakeTaggedClip(const ColorDescription& c) {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), 6, 3, false);
    VideoTrackInfo t = sherpa_onnx::video::test::DefaultTrack();
    t.color = c;
    // What the demuxer derives from the same field.
    t.range = c.range == 2 ? ColorRange::Full : ColorRange::Limited;
    src->SetTrack(t);
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }
};

TEST_P(ExportColorTest, ContainerCarriesTheSourceDescription) {
  const ExportFormatCase fc = std::get<0>(GetParam());
  const ColorCase cc = std::get<1>(GetParam());
  auto e = MakeTaggedClip(cc.color);
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_color_" + fc.format + "_" + cc.name +
                           "." + fc.ext;
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::H264;
  opts.bitrate = 500000;
  auto st =
      VideoExportSession::Run(e->id(), path, fc.format, opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  const ColorDescription got = ProbedColor(path);
  EXPECT_EQ(got.primaries, cc.expected.primaries) << fc.format;
  EXPECT_EQ(got.transfer, cc.expected.transfer) << fc.format;
  EXPECT_EQ(got.matrix, cc.expected.matrix) << fc.format;
  // The mov muxer writes a QuickTime `nclc` colr atom, which has no range
  // field; mp4 and mkv carry it.
  if (std::string(fc.format) != "mov") {
    EXPECT_EQ(got.range, cc.expected.range) << fc.format;
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

INSTANTIATE_TEST_SUITE_P(
    ContainersAndSources, ExportColorTest,
    ::testing::Combine(
        ::testing::Values(ExportFormatCase{"mp4", "mp4", "mov"},
                          ExportFormatCase{"mov", "mov", "mov"},
                          ExportFormatCase{"mkv", "mkv", "matroska"}),
        ::testing::Values(
            ColorCase{"bt709", {1, 1, 1, 1}, {1, 1, 1, 1}},
            ColorCase{"bt601", {6, 6, 6, 1}, {6, 6, 6, 1}},
            // E25: an HLG source is tone mapped to SDR BT.709 (limited range) by default.
            ColorCase{"bt2020hlg_full", {9, 18, 9, 2}, {1, 1, 1, 1}},
            ColorCase{"matrix_only", {2, 2, 1, 1}, {1, 1, 1, 1}},
            ColorCase{"primaries_only", {1, 2, 2, 1}, {1, 6, 6, 1}},
            ColorCase{"untagged", {2, 2, 2, 0}, {6, 6, 6, 1}})),
    [](const ::testing::TestParamInfo<std::tuple<ExportFormatCase, ColorCase>>&
           info) {
      return std::string(std::get<0>(info.param).format) + "_" +
             std::get<1>(info.param).name;
    });

class ExportColorVp9Test : public ExportColorTest {};

TEST_P(ExportColorVp9Test, WebmAndBitstreamCarryTheSourceDescription) {
  if (!HostFfmpegHasSoftwareVp9Encoder()) {
    GTEST_SKIP() << "FFmpeg in use has no software VP9 encoder (no libvpx)";
  }
  RegisterBundledVideoSwEncoders();
  const ColorCase cc = std::get<1>(GetParam());
  auto e = MakeTaggedClip(cc.color);
  ASSERT_NE(e, nullptr);
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_color_vp9_" + cc.name + ".webm";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.codec = VideoCodec::Vp9;
  opts.bitrate = 200000;
  opts.encodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st =
      VideoExportSession::Run(e->id(), path, "webm", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  // Container (WebM Colour element).
  const ColorDescription got = ProbedColor(path);
  EXPECT_EQ(got.primaries, cc.expected.primaries);
  EXPECT_EQ(got.transfer, cc.expected.transfer);
  EXPECT_EQ(got.matrix, cc.expected.matrix);

  // Bitstream (VP9 colour config): matrix and range only.
  const int expectedRange = cc.expected.range;
  EXPECT_EQ(got.range, expectedRange);
  int matrix = -1;
  int range = -1;
  if (BitstreamColor(path, &matrix, &range)) {
    EXPECT_EQ(matrix, cc.expected.matrix) << "VP9 bitstream colour space";
    EXPECT_EQ(range, expectedRange) << "VP9 bitstream colour range";
  } else {
    ADD_FAILURE() << "could not decode the first VP9 frame";
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

INSTANTIATE_TEST_SUITE_P(
    Sources, ExportColorVp9Test,
    ::testing::Combine(
        ::testing::Values(ExportFormatCase{"webm", "webm", "matroska"}),
        ::testing::Values(
            ColorCase{"bt709", {1, 1, 1, 1}, {1, 1, 1, 1}},
            ColorCase{"bt601", {6, 6, 6, 1}, {6, 6, 6, 1}},
            ColorCase{"bt2020hlg_full", {9, 18, 9, 2}, {1, 1, 1, 1}},
            ColorCase{"matrix_only", {2, 2, 1, 1}, {1, 1, 1, 1}},
            ColorCase{"primaries_only", {1, 2, 2, 1}, {1, 6, 6, 1}},
            ColorCase{"untagged", {2, 2, 2, 0}, {6, 6, 6, 1}})),
    [](const ::testing::TestParamInfo<std::tuple<ExportFormatCase, ColorCase>>&
           info) {
      return std::string(std::get<1>(info.param).name);
    });


// End to end from real files: demux, software decode, export.
struct ColorFileCase {
  const char* name;
  const char* file;
  /** What the demuxer reads. */
  ColorDescription expected;
  /** What the export writes (every field; see ColorCase). */
  ColorDescription exported;
};

class ExportColorFileTest
    : public ExportSessionTest,
      public ::testing::WithParamInterface<ColorFileCase> {};

TEST_P(ExportColorFileTest, DemuxerReadsAndExportKeepsTheDescription) {
  const ColorFileCase c = GetParam();
  const std::string src = std::string("test/fixtures/videobuffer/") + c.file;
  if (!std::ifstream(src).good()) {
    GTEST_SKIP() << "missing " << c.file;
  }
  {
    FfmpegDemuxer demux;
    const int prevLog = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    auto open = demux.Open(src);
    av_log_set_level(prevLog);
    ASSERT_TRUE(open.ok) << open.errorMessage;
    EXPECT_EQ(demux.track().color, c.expected) << "demuxer";
  }
  // Real software decode (the fixture's SetUp registered fake providers).
  ResetDecoderFactoryForTest();
  RegisterBundledVideoSwDecoders();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(src);
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string path = std::string(::testing::TempDir()) +
                           "sherpa_export_colorfile_" + c.name + ".mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  auto st = VideoExportSession::Run(opened.value->id(), path, "mp4", opts,
                                    nullptr, nullptr);
  if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
    VideoRegistry::Instance().Release(opened.value->id());
    GTEST_SKIP() << "no host decoder for " << c.file;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(ProbedColor(path), c.exported) << "exported mp4";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(opened.value->id());
}

INSTANTIATE_TEST_SUITE_P(
    Files, ExportColorFileTest,
    ::testing::Values(
        ColorFileCase{"bt709", "colour_bt709.mp4", {1, 1, 1, 1}, {1, 1, 1, 1}},
        ColorFileCase{"bt601", "colour_bt601.mp4", {6, 6, 6, 1}, {6, 6, 6, 1}},
        // Untagged: the export writes what it converted to (BT.601 for the
        // 160x120 clip, SMPTE 170M primaries and curve, limited range).
        ColorFileCase{"untagged", "colour_untagged.mp4", {2, 2, 2, 0}, {6, 6, 6, 1}},
        // No `colr` box, the colour is only in the SPS VUI.
        ColorFileCase{"vui_h264", "colour_vui_h264.mp4", {1, 1, 1, 1}, {1, 1, 1, 1}},
        ColorFileCase{"vui_hevc", "colour_vui_hevc.mp4", {1, 1, 1, 1}, {1, 1, 1, 1}},
        // VUI says BT.709, `colr` says BT.601: the container wins.
        ColorFileCase{"colr_over_vui", "colour_vui709_colr601_h264.mp4", {6, 6, 6, 1},
                      {6, 6, 6, 1}},
        // 10-bit HLG: E25 tone maps it to 8-bit SDR BT.709 (dynamicRange's default);
        // before P9 the HLG curve stayed in 8-bit pixels and the tag said HLG.
        ColorFileCase{"hevc10_hlg", "colour_hevc10_hlg.mp4", {9, 18, 9, 1}, {1, 1, 1, 1}}),
    [](const ::testing::TestParamInfo<ColorFileCase>& info) {
      return std::string(info.param.name);
    });


// ---------------------------------------------------------------------------
// The description follows the decoder that delivers the pixels.
// ---------------------------------------------------------------------------

namespace {

/** A decoder that rescales to video range whatever the stream says (the way
 *  VideoToolbox is configured, or a hardware decoder on the emulator). */
class RescalingFake : public FakeDecoderBackend {
 public:
  ColorRange OutputRange(const VideoTrackInfo&) const override {
    return ColorRange::Limited;
  }
};

/** Hardware fake that reports video range and stops decoding after `limit`
 *  packets, like a MediaCodec that gives up midstream. */
class DiesAfterFake : public RescalingFake {
 public:
  explicit DiesAfterFake(int limit) : limit_(limit) {}
  Status Submit(const EncodedPacket& p) override {
    if (++submits_ > limit_) {
      return Status::Fail(kErrDecodeFailed, "decoder gave up");
    }
    return FakeDecoderBackend::Submit(p);
  }

 private:
  int limit_;
  int submits_ = 0;
};

/** Pass-through software fake: reports the stream's range (Full here). */
class PassThroughSoftwareFake : public FakeDecoderBackend {};

/** Records the first luma byte of every frame it is given. */
class LumaRecordingEncoder : public FakeEncoder {
 public:
  explicit LumaRecordingEncoder(std::vector<int>* lumas) : lumas_(lumas) {}
  Status Encode(const RawFrame& frame,
                std::vector<EncodedPacket>* out) override {
    lumas_->push_back(frame.nv12.y.data[0]);
    return FakeEncoder::Encode(frame, out);
  }

 private:
  std::vector<int>* lumas_;
};

int FullToLimited(int y) {
  return static_cast<int>(16.0 + y * 219.0 / 255.0 + 0.5);
}

}  // namespace

class ExportColorFollowsDecoderTest : public ExportSessionTest {
 protected:
  void TearDown() override {
    // The fallback test leaves a software row and an opener behind.
    SetNamedDecoderOpener({});
    sherpa_onnx::codec::CodecCatalog::Instance().Clear();
    ExportSessionTest::TearDown();
  }

  std::shared_ptr<OfflineVideoEntry> MakeFullTaggedClip(int frames) {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), frames, 3, false);
    VideoTrackInfo t = sherpa_onnx::video::test::DefaultTrack();
    t.range = ColorRange::Full;
    t.color = {1, 1, 1, 2};  // BT.709, tagged full range
    src->SetTrack(t);
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }
};

// A decoder that hands out video-range pixels for a full-range stream (the
// emulator's goldfish decoder, VideoToolbox): the export is tagged limited.
TEST_F(ExportColorFollowsDecoderTest, RescalingDecoderGivesALimitedTag) {
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new RescalingFake());
  });
  auto e = MakeFullTaggedClip(6);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_rescaled.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  const ColorDescription got = ProbedColor(path);
  EXPECT_EQ(got.range, AVCOL_RANGE_MPEG) << "pixels are video range";
  EXPECT_EQ(got.matrix, 1) << "matrix still the source's";
  EXPECT_EQ(got.primaries, 1);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// A pass-through decoder keeps the source's range.
TEST_F(ExportColorFollowsDecoderTest, PassThroughDecoderKeepsTheFullTag) {
  auto e = MakeFullTaggedClip(6);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_passthrough.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(ProbedColor(path).range, AVCOL_RANGE_JPEG);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// Hardware (reports video range) gives up after a few packets and the entry
// falls back to a pass-through software decoder (full range). The encoder was
// configured once, as limited: the later frames are converted to limited.
TEST_F(ExportColorFollowsDecoderTest, FallbackFramesAreConvertedToTheConfiguredRange) {
  using sherpa_onnx::codec::CodecCatalog;
  CodecCatalog::Instance().Clear();
  RegisterFakeDecoderProvidersForTest();
  RegisterFakeEncoderProvidersForTest();
  RegisterNamedVideoCodec("mc.sw", "h264", false, false, 0, 0, 4096, 4096, 2, 2,
                          0, 16, 16, 4, 0);
  SetNamedDecoderOpener([](const std::string& name)
                            -> std::unique_ptr<DecoderBackend> {
    if (name == "mc.sw") {
      return std::unique_ptr<DecoderBackend>(new PassThroughSoftwareFake());
    }
    return nullptr;
  });
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new DiesAfterFake(4));
  });
  std::vector<int> lumas;
  RegisterEncoderFactory([&lumas]() {
    return std::unique_ptr<EncoderBackend>(new LumaRecordingEncoder(&lumas));
  });

  const int frames = 10;
  auto e = MakeFullTaggedClip(frames);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_fallback.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  SetNamedDecoderOpener({});
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  EXPECT_EQ(ProbedColor(path).range, AVCOL_RANGE_MPEG)
      << "the first decoder delivered video range";
  ASSERT_EQ(static_cast<int>(lumas.size()), frames);
  int firstConverted = -1;
  for (int i = 0; i < frames; ++i) {
    const int raw = FakeDecoderBackend::IdentityLuma(i);
    if (lumas[i] != raw && firstConverted < 0) {
      firstConverted = i;
    }
  }
  ASSERT_GT(firstConverted, 0) << "the hardware decoder delivered some frames";
  for (int i = 0; i < frames; ++i) {
    const int raw = FakeDecoderBackend::IdentityLuma(i);
    EXPECT_EQ(lumas[i], i < firstConverted ? raw : FullToLimited(raw))
        << "frame " << i;
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// ---------------------------------------------------------------------------
// Segments and blanks follow the configured range: the first decoder of the
// first source piece decides it, and every later frame, black ones included,
// is in it.
// ---------------------------------------------------------------------------

namespace {

constexpr int64_t kFrameUs = 33333;

ExportRange SourceFrames(int first, int count) {
  ExportRange r;
  r.fromUs = static_cast<int64_t>(first) * kFrameUs;
  r.toUs = static_cast<int64_t>(first + count) * kFrameUs;
  return r;
}

}  // namespace

// Full-range source, a decoder that rescales to video range, two ranges with a
// blank between them: the file is tagged limited and the blank frames are
// black in limited range (Y = 16), not in the source's declared full range.
TEST_F(ExportColorFollowsDecoderTest, SegmentsAndBlankOfAFullSourceAreLimited) {
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new RescalingFake());
  });
  std::vector<int> lumas;
  RegisterEncoderFactory([&lumas]() {
    return std::unique_ptr<EncoderBackend>(new LumaRecordingEncoder(&lumas));
  });
  auto e = MakeFullTaggedClip(30);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_seg_blank_limited.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  opts.segments = {SourceFrames(0, 5), ExportRange::Blank(100000),
                   SourceFrames(10, 5)};
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  EXPECT_EQ(ProbedColor(path).range, AVCOL_RANGE_MPEG);
  ASSERT_EQ(lumas.size(), 13u) << "5 + 3 black (0.1 s at 30 fps) + 5";
  for (int k = 0; k < 5; ++k) {
    EXPECT_EQ(lumas[k], FakeDecoderBackend::IdentityLuma(k)) << "frame " << k;
    EXPECT_EQ(lumas[8 + k], FakeDecoderBackend::IdentityLuma(10 + k))
        << "frame " << 10 + k;
  }
  for (int k = 5; k < 8; ++k) {
    EXPECT_EQ(lumas[k], 16) << "blank frame " << k;
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// A blank in front: the colour description still comes from the decoder of the
// first source piece, which is opened (and its first frame decoded) before the
// encoder and while the black frames are still ahead of it.
TEST_F(ExportColorFollowsDecoderTest, LeadingBlankFollowsTheFirstSourcePiece) {
  RegisterDecoderFactory([]() {
    return std::unique_ptr<DecoderBackend>(new RescalingFake());
  });
  std::vector<int> lumas;
  RegisterEncoderFactory([&lumas]() {
    return std::unique_ptr<EncoderBackend>(new LumaRecordingEncoder(&lumas));
  });
  auto e = MakeFullTaggedClip(30);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_lead_blank.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  opts.segments = {ExportRange::Blank(100000), SourceFrames(0, 4)};
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  EXPECT_EQ(ProbedColor(path).range, AVCOL_RANGE_MPEG);
  ASSERT_EQ(lumas.size(), 7u);
  for (int k = 0; k < 3; ++k) {
    EXPECT_EQ(lumas[k], 16) << "blank frame " << k;
  }
  for (int k = 0; k < 4; ++k) {
    EXPECT_EQ(lumas[3 + k], FakeDecoderBackend::IdentityLuma(k))
        << "source frame " << k << " is handed out once, in order";
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// A pass-through decoder keeps the full range: the blanks are black in full
// range (Y = 0), so the one tag is true for them too.
TEST_F(ExportColorFollowsDecoderTest, SegmentsAndBlankOfAFullSourceStayFull) {
  std::vector<int> lumas;
  RegisterEncoderFactory([&lumas]() {
    return std::unique_ptr<EncoderBackend>(new LumaRecordingEncoder(&lumas));
  });
  auto e = MakeFullTaggedClip(30);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_seg_blank_full.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  opts.segments = {SourceFrames(0, 5), ExportRange::Blank(100000),
                   SourceFrames(10, 5)};
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;

  EXPECT_EQ(ProbedColor(path).range, AVCOL_RANGE_JPEG);
  ASSERT_EQ(lumas.size(), 13u);
  for (int k = 5; k < 8; ++k) {
    EXPECT_EQ(lumas[k], 0) << "blank frame " << k;
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

// An encoder that fails on a frame of the second range, after a blank: no file
// is left behind, and the decoder session is released for the next export.
TEST_F(ExportColorFollowsDecoderTest, FailedSegmentedExportLeavesNoFile) {
  RegisterEncoderFactory([]() {
    return std::unique_ptr<EncoderBackend>(new StoppingEncoder(10, nullptr));
  });
  auto e = MakeFullTaggedClip(30);
  ASSERT_NE(e, nullptr);
  const std::string path =
      std::string(::testing::TempDir()) + "sherpa_export_seg_fail.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.bitrate = 500000;
  opts.segments = {SourceFrames(0, 5), ExportRange::Blank(100000),
                   SourceFrames(10, 5)};
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncodeFailed);
  EXPECT_FALSE(FileExists(path));

  // Same clip, same session: a second export works and writes its file.
  RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
  auto again = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  EXPECT_TRUE(again.ok) << again.errorCode << " " << again.errorMessage;
  EXPECT_TRUE(FileExists(path));
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

#endif  // HAVE_FFMPEG

#ifdef HAVE_FFMPEG
// The clip's sound is dropped (video only) only when the build has no audio
// encoder. Any other failure of the audio writer (here its resampler, from a
// source at 0 Hz) fails the muxer: before, the muxer went on with a writer
// that looked open and crashed on the first video packet.
TEST(ExportMuxerAudio, AnAudioWriterThatFailsToOpenFailsTheExport) {
  struct ZeroRate : ExportPcmSource {
    int sampleRate() const override { return 0; }
    int64_t frameCount() const override { return 48000; }
    int64_t Read(int64_t, float* dst, int64_t count) override {
      std::fill(dst, dst + count, 0.f);
      return count;
    }
  };
  ZeroRate pcm;
  ExportMuxSpec spec;
  spec.outPath = ::testing::TempDir() + "/mux_audio_open_fail.mp4";
  spec.format = "mp4";
  spec.codec = VideoCodec::H264;
  spec.width = 64;
  spec.height = 64;
  spec.bitrate = 100000;
  spec.totalUs = 1'000'000;
  spec.pcm = &pcm;
  spec.pcmRequired = false;  // the clip's track
  ExportMuxer mux;
  const Status st = mux.Open(spec);
  EXPECT_FALSE(st.ok) << "the muxer kept a half-open audio writer";
  EXPECT_NE(st.errorMessage.find("audio"), std::string::npos) << st.errorMessage;
}

// A cancel that arrives after the last frame (the encoder's flush, the mux's
// end) fails a video-only export as it fails one with sound: no trailer, no file.
TEST(ExportMuxerAudio, ACancelAtTheEndOfAVideoOnlyExportLeavesNoFile) {
  ExportMuxSpec spec;
  spec.outPath = ::testing::TempDir() + "/mux_cancel_at_finish.mp4";
  std::remove(spec.outPath.c_str());
  spec.format = "mp4";
  spec.codec = VideoCodec::H264;
  spec.width = 64;
  spec.height = 64;
  spec.bitrate = 100000;
  spec.totalUs = 1'000'000;
  std::atomic<bool> cancel{false};
  {
    ExportMuxer mux;
    ASSERT_TRUE(mux.Open(spec).ok);
    cancel = true;
    const Status st = mux.Finish(&cancel);
    EXPECT_FALSE(st.ok) << "the cancel was ignored";
    EXPECT_EQ(st.errorCode, kErrCancelled);
  }
  FILE* f = std::fopen(spec.outPath.c_str(), "rb");
  EXPECT_EQ(f, nullptr) << "a cancelled export left its file";
  if (f != nullptr) std::fclose(f);
}
#endif  // HAVE_FFMPEG
