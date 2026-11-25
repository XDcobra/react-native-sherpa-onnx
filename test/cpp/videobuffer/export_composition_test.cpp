// exportVideo composition: segments (output timeline from 0), audio from a PCM
// source / AudioBuffer, overlay images, progress phases.

#include "AudioRegistry.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "mix/AudioMixer.h"
#include "encode/EncoderBackend.h"
#include "encode/ExportAudio.h"
#include "encode/ExportPlan.h"
#include "encode/FakeEncoder.h"
#include "encode/OverlayCompositor.h"
#include "encode/VideoExportSession.h"
#include "synth.h"

#include "image/decode/vendor/stb_image_write.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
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

namespace {

constexpr int64_t kFrameUs = 33333;

std::string TempPath(const std::string& name) {
  return std::string(::testing::TempDir()) + name;
}

/** Writes a `w`×`h` RGBA PNG filled with one colour. */
std::string WritePng(const std::string& name, int w, int h, uint8_t r, uint8_t g,
                     uint8_t b, uint8_t a) {
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < px.size(); i += 4) {
    px[i] = r;
    px[i + 1] = g;
    px[i + 2] = b;
    px[i + 3] = a;
  }
  const std::string path = TempPath(name);
  FILE* f = fopen(path.c_str(), "wb");
  EXPECT_NE(f, nullptr);
  // The SDK builds stb_image_write with STBI_WRITE_NO_STDIO.
  EXPECT_NE(stbi_write_png_to_func(
                [](void* ctx, void* data, int size) {
                  fwrite(data, 1, static_cast<size_t>(size), static_cast<FILE*>(ctx));
                },
                f, w, h, 4, px.data(), w * 4),
            0);
  fclose(f);
  return path;
}

/** Mono sine PCM. */
class SinePcm : public ExportPcmSource {
 public:
  SinePcm(int rate, int64_t frames) : rate_(rate), frames_(frames) {}
  int sampleRate() const override { return rate_; }
  int64_t frameCount() const override { return frames_; }
  int64_t Read(int64_t offset, float* dst, int64_t count) override {
    if (offset >= frames_) return 0;
    const int64_t n = std::min(count, frames_ - offset);
    for (int64_t i = 0; i < n; ++i) {
      dst[i] = 0.25f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 *
                                                   (offset + i) / rate_));
    }
    return n;
  }

 private:
  int rate_;
  int64_t frames_;
};

/** Records the luma at one pixel, the size and the pts of every frame it encodes. */
struct Captured {
  std::vector<int64_t> pts;
  std::vector<int> probeY;
  std::vector<int> probeUV;
  std::vector<std::pair<int, int>> sizes;
};

class CapturingEncoder : public FakeEncoder {
 public:
  CapturingEncoder(Captured* out, int px, int py) : out_(out), px_(px), py_(py) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    out_->pts.push_back(frame.ptsUs);
    out_->probeY.push_back(
        frame.nv12.y.data[static_cast<size_t>(py_) * frame.nv12.y.stride + px_]);
    out_->probeUV.push_back(
        frame.nv12.uv.data[static_cast<size_t>(py_ / 2) * frame.nv12.uv.stride + px_]);
    out_->sizes.emplace_back(frame.nv12.width, frame.nv12.height);
    return FakeEncoder::Encode(frame, out);
  }

 private:
  Captured* out_;
  int px_;
  int py_;
};

}  // namespace

// --------------------------------------------------------------------------
// VideoExportSession with segments / audio / overlays

class ExportCompositionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RegisterDecoderFactory([]() {
      return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend());
    });
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new CapturingEncoder(&cap_, 32, 24));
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
  std::shared_ptr<OfflineVideoEntry> MakeClip(int frames) {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), frames, 3, false);
    return VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  }
  Captured cap_;
};

#ifdef HAVE_FFMPEG
TEST_F(ExportCompositionTest, SegmentsAreRestampedOntoOneOutputTimeline) {
  auto e = MakeClip(30);
  ASSERT_NE(e, nullptr);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  // Frames 20..24, then 0..4: any order, output starts at 0.
  opts.segments = {{20 * kFrameUs, 25 * kFrameUs}, {0, 5 * kFrameUs}};
  const std::string path = TempPath("compose_segments.mkv");
  auto st = VideoExportSession::Run(e->id(), path, "mkv", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(cap_.pts.size(), 10u);
  EXPECT_EQ(cap_.pts.front(), 0);
  for (size_t i = 1; i < cap_.pts.size(); ++i) {
    EXPECT_GT(cap_.pts[i], cap_.pts[i - 1]) << "monotonic at " << i;
  }
  EXPECT_EQ(cap_.pts[5], 5 * kFrameUs) << "second segment starts where the first ends";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, RangeExportStartsAtZero) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.fromUs = 10 * kFrameUs;
  opts.toUs = 20 * kFrameUs;
  const std::string path = TempPath("compose_range.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(cap_.pts.size(), 10u);
  EXPECT_EQ(cap_.pts.front(), 0);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, SegmentOutsideClipRejected) {
  auto e = MakeClip(10);
  VideoExportOptions opts;
  opts.segments = {{100 * kFrameUs, 110 * kFrameUs}};
  auto st = VideoExportSession::Run(e->id(), TempPath("x.mp4"), "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, PcmWithoutSourceRejected) {
  auto e = MakeClip(10);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::Pcm;
  auto st = VideoExportSession::Run(e->id(), TempPath("x.mp4"), "mp4", opts,
                                    nullptr, nullptr);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, OverlayIsBlendedBeforeEncoding) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  ExportOverlaySpec ov;
  ov.imagePath = WritePng("ov_export.png", 8, 8, 255, 255, 255, 255);
  ov.fromUs = 10 * kFrameUs;
  ov.toUs = 20 * kFrameUs;
  ov.x = 0.25;
  ov.y = 0.25;
  ov.w = 0.5;
  ov.h = 0.5;
  opts.overlays = {ov};
  opts.segments = {{5 * kFrameUs, 30 * kFrameUs}};
  const std::string path = TempPath("compose_overlay.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(cap_.probeY.size(), 25u);
  for (size_t i = 0; i < cap_.pts.size(); ++i) {
    const bool visible = cap_.pts[i] >= ov.fromUs && cap_.pts[i] < ov.toUs;
    if (visible) {
      EXPECT_EQ(cap_.probeY[i], 235) << "frame " << i;
    } else {
      EXPECT_NE(cap_.probeY[i], 235) << "frame " << i;
    }
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, BlankSegmentsAreBlackFramesOnTheOutputTimeline) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  // Source frames 10..14 and 20..22 (luma 16 + 7·i, never black), blanks of
  // 4, 3 and 2 frames at the start, between and at the end.
  opts.segments = {ExportRange::Blank(4 * kFrameUs),
                   {10 * kFrameUs, 15 * kFrameUs},
                   ExportRange::Blank(3 * kFrameUs),
                   {20 * kFrameUs, 23 * kFrameUs},
                   ExportRange::Blank(2 * kFrameUs)};
  const std::string path = TempPath("compose_blank.mkv");
  auto st = VideoExportSession::Run(e->id(), path, "mkv", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  // Expected source index per output frame; -1 = black.
  const std::vector<int> expect = {-1, -1, -1, -1, 10, 11, 12, 13, 14,
                                   -1, -1, -1, 20, 21, 22, -1, -1};
  ASSERT_EQ(cap_.pts.size(), expect.size());
  EXPECT_EQ(cap_.pts.front(), 0);
  for (size_t i = 0; i < expect.size(); ++i) {
    if (i > 0) {
      EXPECT_GT(cap_.pts[i], cap_.pts[i - 1]) << "monotonic at " << i;
    }
    const int want = expect[i] < 0 ? 16 : FakeDecoderBackend::IdentityLuma(expect[i]);
    EXPECT_EQ(cap_.probeY[i], want) << "frame " << i;
    EXPECT_EQ(cap_.probeUV[i], 128) << "frame " << i;
    EXPECT_EQ(cap_.sizes[i], cap_.sizes.front()) << "same size as decoded frames, " << i;
  }
  // A blank lasts whole frames on the exact 30 fps grid: 4 frames end at
  // 133333 us, 3 frames last 100000 us. The source frames are 33333 us apart.
  EXPECT_EQ(cap_.pts[4], 133333) << "the clip starts where the blank ends";
  EXPECT_EQ(cap_.pts[9], 133333 + 5 * kFrameUs)
      << "the middle blank starts after the clip";
  EXPECT_EQ(cap_.pts[12], 133333 + 5 * kFrameUs + 100000);
  EXPECT_EQ(cap_.pts[15], 133333 + 8 * kFrameUs + 100000);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, BlankUsesTheBlackLevelOfTheRange) {
  auto src = std::make_unique<MemoryPacketSource>();
  FillIpp(src.get(), 10, 3, false);
  VideoTrackInfo track = sherpa_onnx::video::test::DefaultTrack();
  track.range = ColorRange::Full;
  src->SetTrack(track);
  auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  ASSERT_NE(e, nullptr);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.segments = {ExportRange::Blank(2 * kFrameUs)};
  const std::string path = TempPath("compose_blank_full.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(cap_.probeY.size(), 2u);
  EXPECT_EQ(cap_.probeY[0], 0) << "full range black";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, OverlayShowsOnABlank) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  ExportOverlaySpec ov;
  ov.imagePath = WritePng("ov_blank.png", 8, 8, 255, 255, 255, 255);
  ov.fromUs = 2 * kFrameUs;
  ov.toUs = 4 * kFrameUs;
  ov.x = 0.25;
  ov.y = 0.25;
  ov.w = 0.5;
  ov.h = 0.5;
  opts.overlays = {ov};
  opts.segments = {{10 * kFrameUs, 12 * kFrameUs}, ExportRange::Blank(4 * kFrameUs)};
  const std::string path = TempPath("compose_blank_overlay.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(cap_.probeY.size(), 6u);
  EXPECT_EQ(cap_.probeY[2], 235) << "overlay on black, output time";
  EXPECT_EQ(cap_.probeY[3], 235);
  EXPECT_EQ(cap_.probeY[4], 16) << "black again after the overlay";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, ProgressIsMonotonicWithPhasesAndOneHundredOnce) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::vector<int> pcts;
  std::vector<ExportPhase> phases;
  const std::string path = TempPath("compose_progress.mp4");
  auto st = VideoExportSession::Run(
      e->id(), path, "mp4", opts, nullptr,
      [&](int p, int64_t, ExportPhase ph) {
        pcts.push_back(p);
        phases.push_back(ph);
      });
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_GE(pcts.size(), 3u);
  for (size_t i = 1; i < pcts.size(); ++i) {
    EXPECT_GE(pcts[i], pcts[i - 1]);
  }
  EXPECT_EQ(pcts.back(), 100);
  EXPECT_EQ(std::count(pcts.begin(), pcts.end(), 100), 1);
  EXPECT_NE(std::find(phases.begin(), phases.end(), ExportPhase::Video), phases.end());
  EXPECT_EQ(phases.back(), ExportPhase::Finishing);
  EXPECT_LE(pcts.size(), 102u) << "only on change";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

namespace {

struct StreamFacts {
  bool hasAudio = false;
  int64_t audioDurationUs = 0;
  int64_t videoDurationUs = 0;
  int64_t firstVideoPtsUs = -1;
  std::string audioCodec;
  int audioRate = 0;
  int audioChannels = 0;
  bool audioDefault = false;
  bool videoDefault = false;
};

StreamFacts Probe(const std::string& path) {
  StreamFacts f;
  AVFormatContext* fmt = nullptr;
  const int prev = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    av_log_set_level(prev);
    return f;
  }
  avformat_find_stream_info(fmt, nullptr);
  av_log_set_level(prev);
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    const bool def = (fmt->streams[i]->disposition & AV_DISPOSITION_DEFAULT) != 0;
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) f.audioDefault = def;
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) f.videoDefault = def;
  }
  AVPacket* pkt = av_packet_alloc();
  int64_t aEnd = 0;
  int64_t vEnd = 0;
  while (av_read_frame(fmt, pkt) >= 0) {
    AVStream* s = fmt->streams[pkt->stream_index];
    const int64_t pts = av_rescale_q(pkt->pts, s->time_base, AVRational{1, 1000000});
    const int64_t dur = av_rescale_q(pkt->duration, s->time_base, AVRational{1, 1000000});
    if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
      f.hasAudio = true;
      f.audioCodec = avcodec_get_name(s->codecpar->codec_id);
      f.audioRate = s->codecpar->sample_rate;
      f.audioChannels = s->codecpar->ch_layout.nb_channels;
      aEnd = std::max(aEnd, pts + dur);
    } else if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      if (f.firstVideoPtsUs < 0 || pts < f.firstVideoPtsUs) f.firstVideoPtsUs = pts;
      vEnd = std::max(vEnd, pts + dur);
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  avformat_close_input(&fmt);
  f.audioDurationUs = aEnd;
  f.videoDurationUs = vEnd;
  return f;
}

}  // namespace

TEST_F(ExportCompositionTest, PcmAudioBecomesTheSoundTrack) {
  struct Case {
    const char* format;
    int rate;
    const char* codec;
  };
  for (const Case c : {Case{"mp4", 48000, "aac"}, Case{"mov", 16000, "aac"},
                       Case{"mkv", 44100, "opus"}, Case{"webm", 48000, "opus"},
                       // Above 48 kHz: resampled down to whole Opus frames.
                       Case{"mkv", 96000, "opus"}}) {
    cap_ = Captured{};
    auto e = MakeClip(30);
    VideoExportOptions opts;
    opts.audioSource = ExportAudioSource::Pcm;
    // Shorter than the picture: padded with silence to the video length.
    opts.audioPcm = std::make_shared<SinePcm>(c.rate, c.rate / 2);
    const std::string path = TempPath(std::string("compose_pcm.") + c.format);
    unlink(path.c_str());
    auto st = VideoExportSession::Run(e->id(), path, c.format, opts, nullptr, nullptr);
    ASSERT_TRUE(st.ok) << c.format << " " << st.errorCode << " " << st.errorMessage;
    const StreamFacts f = Probe(path);
    EXPECT_TRUE(f.hasAudio) << c.format;
    EXPECT_EQ(f.audioCodec, c.codec) << c.format;
    // Matroska keeps FlagDefault as written; the single tracks are default.
    EXPECT_TRUE(f.audioDefault) << c.format;
    EXPECT_TRUE(f.videoDefault) << c.format;
    EXPECT_EQ(f.firstVideoPtsUs, 0) << c.format;
    // 30 frames ≈ 1 s; one audio frame of slack for codec framing.
    EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 30.0 * kFrameUs, 25'000.0)
        << c.format;
    unlink(path.c_str());
    VideoRegistry::Instance().Release(e->id());
  }
}

TEST_F(ExportCompositionTest, PcmAudioIsInterleavedWithVideo) {
  auto e = MakeClip(90);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::Pcm;
  opts.audioPcm = std::make_shared<SinePcm>(48000, 48000 * 3);
  const std::string path = TempPath("compose_interleave.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  AVFormatContext* fmt = nullptr;
  ASSERT_GE(avformat_open_input(&fmt, path.c_str(), nullptr, nullptr), 0);
  avformat_find_stream_info(fmt, nullptr);
  AVPacket* pkt = av_packet_alloc();
  int64_t lastPos = -1;
  int switches = 0;
  int lastStream = -1;
  while (av_read_frame(fmt, pkt) >= 0) {
    if (lastStream >= 0 && pkt->stream_index != lastStream) ++switches;
    lastStream = pkt->stream_index;
    lastPos = pkt->pos;
    av_packet_unref(pkt);
  }
  (void)lastPos;
  av_packet_free(&pkt);
  avformat_close_input(&fmt);
  // Audio written alongside the video (chunks alternate), not all after it.
  EXPECT_GT(switches, 4);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, ExportFromAudioBuffer) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::vector<float> samples(16000);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = 0.2f * static_cast<float>(std::sin(2.0 * M_PI * 300.0 * i / 16000.0));
  }
  std::string json, code, msg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 16000,
                                             1, &json, &code, &msg));
  const auto at = json.find("off_");
  const std::string id = json.substr(at, json.find('"', at) - at);
  auto src = mix::BufferMixSource(id);
  ASSERT_TRUE(src.ok());

  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::Pcm;
  opts.audioPcm = std::move(src.value);
  const std::string path = TempPath("compose_buffer.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  const StreamFacts f = Probe(path);
  EXPECT_TRUE(f.hasAudio);
  EXPECT_EQ(f.audioRate, 16000);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

/** Mean absolute sample value of the first audio stream in `[fromUs, toUs)`. */
double AudioLevel(const std::string& path, int64_t fromUs, int64_t toUs) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return -1;
  avformat_find_stream_info(fmt, nullptr);
  const int si = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (si < 0) {
    avformat_close_input(&fmt);
    return -1;
  }
  AVStream* st = fmt->streams[si];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* dec = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(dec, st->codecpar);
  avcodec_open2(dec, codec, nullptr);
  AVPacket* pkt = av_packet_alloc();
  AVFrame* fr = av_frame_alloc();
  double sum = 0;
  int64_t n = 0;
  auto take = [&]() {
    while (avcodec_receive_frame(dec, fr) == 0) {
      const int64_t t0 = av_rescale_q(fr->pts, st->time_base, AVRational{1, 1000000});
      for (int i = 0; i < fr->nb_samples; ++i) {
        const int64_t t = t0 + static_cast<int64_t>(i) * 1000000 / fr->sample_rate;
        if (t < fromUs || t >= toUs) continue;
        const float v = fr->format == AV_SAMPLE_FMT_FLTP
                            ? reinterpret_cast<const float*>(fr->data[0])[i]
                            : 0.f;
        sum += std::fabs(v);
        ++n;
      }
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == si) {
      avcodec_send_packet(dec, pkt);
      take();
    }
    av_packet_unref(pkt);
  }
  avcodec_send_packet(dec, nullptr);
  take();
  av_frame_free(&fr);
  av_packet_free(&pkt);
  avcodec_free_context(&dec);
  avformat_close_input(&fmt);
  return n > 0 ? sum / static_cast<double>(n) : -1;
}

}  // namespace

TEST_F(ExportCompositionTest, TrackAudioFollowsTheSegments) {
  RegisterBundledVideoSwDecoders();
  if (access(Fixture("av_h264_aac.mp4").c_str(), F_OK) != 0) {
    GTEST_SKIP() << "fixture missing";
  }
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  VideoExportOptions opts;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  opts.segments = {{2'000'000, 3'000'000}, {500'000, 1'000'000}};
  const std::string path = TempPath("compose_track.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  if (!st.ok && (st.errorCode == kErrSwDecoderDisabled ||
                 st.errorCode == kErrDecoderUnavailable)) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  const StreamFacts f = Probe(path);
  EXPECT_TRUE(f.hasAudio);
  EXPECT_EQ(f.audioCodec, "aac");
  EXPECT_EQ(f.firstVideoPtsUs, 0);
  EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 1'500'000.0, 25'000.0);
  EXPECT_NEAR(static_cast<double>(f.videoDurationUs), 1'500'000.0, 40'000.0);
  EXPECT_EQ(cap_.pts.size(), 45u) << "30 fps × 1.5 s";
  EXPECT_GT(AudioLevel(path, 100'000, 1'400'000), 0.05) << "the beep is there";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, BlanksOnlyDecodeNothing) {
  auto e = MakeClip(10);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  // 1 s, longer than the 10-frame clip: black video for a sound-only export.
  opts.segments = {ExportRange::Blank(1'000'000)};
  std::vector<int> pcts;
  int64_t lastEncodedUs = 0;
  const std::string path = TempPath("compose_blank_only.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr,
                                    [&](int p, int64_t us, ExportPhase) {
                                      pcts.push_back(p);
                                      lastEncodedUs = us;
                                    });
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  // No decoder session was taken: no decoder was chosen at all.
  EXPECT_TRUE(opts.decoderDecision.provider.empty()) << opts.decoderDecision.provider;
  EXPECT_TRUE(opts.decoderDecision.attempts.empty());
  ASSERT_EQ(cap_.pts.size(), 30u) << "30 fps × 1 s";
  for (size_t i = 0; i < cap_.probeY.size(); ++i) {
    EXPECT_EQ(cap_.probeY[i], 16) << "frame " << i;
  }
  EXPECT_LT(cap_.pts.back(), 1'000'000);
  ASSERT_FALSE(pcts.empty());
  for (size_t i = 1; i < pcts.size(); ++i) {
    EXPECT_GE(pcts[i], pcts[i - 1]);
  }
  EXPECT_EQ(pcts.back(), 100);
  EXPECT_GT(pcts.size(), 10u) << "progress moves through the blank";
  EXPECT_EQ(lastEncodedUs, 1'000'000);
  const StreamFacts f = Probe(path);
  EXPECT_FALSE(f.hasAudio);
  EXPECT_NEAR(static_cast<double>(f.videoDurationUs), 1'000'000.0, 40'000.0);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, TrackAudioIsSilentInABlank) {
  RegisterBundledVideoSwDecoders();
  if (access(Fixture("av_h264_aac.mp4").c_str(), F_OK) != 0) {
    GTEST_SKIP() << "fixture missing";
  }
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  VideoExportOptions opts;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  opts.segments = {{500'000, 1'000'000}, ExportRange::Blank(1'000'000),
                   {2'000'000, 2'500'000}};
  const std::string path = TempPath("compose_track_blank.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  if (!st.ok && (st.errorCode == kErrSwDecoderDisabled ||
                 st.errorCode == kErrDecoderUnavailable)) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  const StreamFacts f = Probe(path);
  EXPECT_TRUE(f.hasAudio);
  EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 2'000'000.0, 25'000.0);
  EXPECT_NEAR(static_cast<double>(f.videoDurationUs), 2'000'000.0, 40'000.0);
  EXPECT_EQ(cap_.pts.size(), 60u) << "30 fps × 2 s";
  EXPECT_GT(AudioLevel(path, 100'000, 450'000), 0.05) << "clip sound before";
  EXPECT_LT(AudioLevel(path, 550'000, 1'450'000), 0.01) << "silence in the blank";
  EXPECT_GT(AudioLevel(path, 1'550'000, 1'900'000), 0.05) << "clip sound after";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, BufferAudioRunsThroughABlank) {
  auto e = MakeClip(30);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::Pcm;
  // The buffer covers the whole output timeline, blank included.
  opts.audioPcm = std::make_shared<SinePcm>(48000, 48000);
  opts.segments = {{10 * kFrameUs, 25 * kFrameUs}, ExportRange::Blank(15 * kFrameUs)};
  const std::string path = TempPath("compose_buffer_blank.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  const StreamFacts f = Probe(path);
  EXPECT_TRUE(f.hasAudio);
  EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 30.0 * kFrameUs, 25'000.0);
  EXPECT_GT(AudioLevel(path, 600'000, 950'000), 0.05) << "the buffer plays on black";
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

namespace {

/** First channel of the first audio stream, decoded, with its sample rate. */
std::vector<float> DecodeAudio(const std::string& path, int* rate) {
  std::vector<float> out;
  *rate = 0;
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return out;
  avformat_find_stream_info(fmt, nullptr);
  const int si = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (si < 0) {
    avformat_close_input(&fmt);
    return out;
  }
  AVStream* st = fmt->streams[si];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* dec = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(dec, st->codecpar);
  avcodec_open2(dec, codec, nullptr);
  *rate = dec->sample_rate;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* fr = av_frame_alloc();
  auto take = [&]() {
    while (avcodec_receive_frame(dec, fr) == 0) {
      if (fr->format != AV_SAMPLE_FMT_FLTP) continue;
      const float* d = reinterpret_cast<const float*>(fr->data[0]);
      out.insert(out.end(), d, d + fr->nb_samples);
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == si) {
      avcodec_send_packet(dec, pkt);
      take();
    }
    av_packet_unref(pkt);
  }
  avcodec_send_packet(dec, nullptr);
  take();
  av_frame_free(&fr);
  av_packet_free(&pkt);
  avcodec_free_context(&dec);
  avformat_close_input(&fmt);
  return out;
}

}  // namespace

/** Times (µs) where a click starts: |sample| above 0.2 after 50 ms of quiet. */
std::vector<int64_t> ClickOnsets(const std::vector<float>& pcm, int rate) {
  std::vector<int64_t> on;
  int64_t last = -1'000'000;
  for (size_t i = 0; i < pcm.size(); ++i) {
    if (std::fabs(pcm[i]) <= 0.2f) continue;
    const int64_t at = static_cast<int64_t>(i);
    if (at - last > rate / 20) {
      on.push_back(at * 1'000'000 / rate);
    }
    last = at;
  }
  return on;
}

// av_clicks_aac.mp4: 3 s at 30 fps, a click every 100 ms of source time.
// In every piece a click must play where the picture shows its source time:
// at piece start + (click - first kept frame pts). The offset of each click
// from there must be the same in every piece as in an export of the whole
// clip, i.e. no seam moves the sound against the picture.
TEST_F(ExportCompositionTest, TrackAudioStartsAndEndsWithEachPiecePicture) {
  RegisterBundledVideoSwDecoders();
  if (access(Fixture("av_clicks_aac.mp4").c_str(), F_OK) != 0) {
    GTEST_SKIP() << "fixture missing";
  }
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  auto exportSegments = [&](const std::vector<ExportRange>& segments,
                            const std::string& name, int* rate) {
    cap_ = Captured{};
    VideoExportOptions opts;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.segments = segments;
    const std::string path = TempPath(name);
    unlink(path.c_str());
    auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
    std::vector<float> pcm;
    if (!st.ok && (st.errorCode == kErrSwDecoderDisabled ||
                   st.errorCode == kErrDecoderUnavailable)) {
      return pcm;
    }
    EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    pcm = DecodeAudio(path, rate);
    unlink(path.c_str());
    return pcm;
  };

  // Reference: the whole clip, where nothing is cut.
  int rate = 0;
  const std::vector<float> whole = exportSegments({{0, 3'000'000}}, "av_whole.mp4", &rate);
  if (whole.empty()) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << "host libav has no H.264 / AAC decoder";
  }
  ASSERT_GT(rate, 0);
  const double audioFrameUs = 1024.0 * 1e6 / rate;  // one AAC frame
  std::vector<int64_t> wholeOffsets;
  for (int64_t o : ClickOnsets(whole, rate)) {
    const int64_t nearest = (o + 50'000) / 100'000 * 100'000;
    wholeOffsets.push_back(o - nearest);
  }
  ASSERT_GE(wholeOffsets.size(), 28u);
  // The whole clip's offset is the reference: it is not checked here, only
  // that cutting into pieces does not change it.
  const int64_t refUs = wholeOffsets[wholeOffsets.size() / 2];
  RecordProperty("whole_clip_click_offset_us", std::to_string(refUs));
  for (int64_t off : wholeOffsets) {
    EXPECT_NEAR(static_cast<double>(off), static_cast<double>(refUs), 200.0);
  }

  // Seams inside frames, out of order, a blank and a sub-frame piece:
  // [1.51, 2.01) → frames 45..59 · [0.11, 0.405) → 3..11 · blank 0.1 s → 3
  // frames · [0.70, 0.95) → 21..27 · [1.005, 1.009) → 30 · [2.5, 3.0) → 75..89.
  struct PieceAv {
    int64_t srcStartUs;  // pts of the first kept frame; < 0: blank
    int64_t outStartUs;
    int64_t durUs;
  };
  const std::vector<PieceAv> pieces = {{1'500'000, 0, 500'000},
                                       {100'000, 500'000, 300'000},
                                       {-1, 800'000, 100'000},
                                       {700'000, 900'000, 233'333},
                                       {1'000'000, 1'133'333, 33'333},
                                       {2'500'000, 1'166'666, 500'000}};
  const int64_t totalUs = 1'666'666;
  const std::vector<float> pcm = exportSegments(
      {{1'510'000, 2'010'000},
       {110'000, 405'000},
       ExportRange::Blank(100'000),
       {700'000, 950'000},
       {1'005'000, 1'009'000},
       {2'500'000, 3'000'000}},
      "av_seams.mp4", &rate);
  ASSERT_FALSE(pcm.empty());
  ASSERT_EQ(cap_.pts.size(), 50u);
  EXPECT_EQ(cap_.pts[15], 500'000);
  EXPECT_EQ(cap_.pts[24], 800'000);
  EXPECT_EQ(cap_.pts[27], 900'000);
  EXPECT_EQ(cap_.pts[34], 1'133'333);
  EXPECT_EQ(cap_.pts[35], 1'166'666);
  EXPECT_NEAR(static_cast<double>(pcm.size()) * 1e6 / rate, totalUs, audioFrameUs)
      << "the sound is as long as the picture";

  const std::vector<int64_t> onsets = ClickOnsets(pcm, rate);
  for (size_t i = 0; i < pieces.size(); ++i) {
    const PieceAv& p = pieces[i];
    // Clicks clear of the seams (the reference offset may move one across).
    const int64_t lo = p.outStartUs + 30'000;
    const int64_t hi = p.outStartUs + p.durUs - 30'000;
    if (p.srcStartUs < 0) {
      // Silence for the blank's length, offset like the rest of the sound.
      for (int64_t o : onsets) {
        EXPECT_FALSE(o >= p.outStartUs + refUs + 5'000 &&
                     o < p.outStartUs + p.durUs + refUs - 5'000)
            << "click at " << o << " in blank " << i;
      }
      continue;
    }
    int checked = 0;
    for (int64_t c = (p.srcStartUs / 100'000) * 100'000; c < p.srcStartUs + p.durUs;
         c += 100'000) {
      const int64_t expected = p.outStartUs + (c - p.srcStartUs) + refUs;
      if (c < p.srcStartUs || expected < lo || expected >= hi) continue;
      int64_t nearest = INT64_MAX;
      for (int64_t o : onsets) {
        if (std::llabs(o - expected) < std::llabs(nearest - expected)) nearest = o;
      }
      ASSERT_NE(nearest, INT64_MAX) << "piece " << i;
      // The sound is where its picture is: the same offset as the whole clip,
      // to within a millisecond (well inside one audio frame).
      EXPECT_NEAR(static_cast<double>(nearest), static_cast<double>(expected), 1'000.0)
          << "piece " << i << " click at source " << c;
      ++checked;
    }
    if (p.durUs >= 200'000) {
      EXPECT_GE(checked, 1) << "piece " << i;
    }
  }
  VideoRegistry::Instance().Release(e->id());
}

// Overlays are timed on the whole-frame output timeline. An overlay that
// spans exactly one piece (here the output times of its seams) is on every
// frame of that piece and on no frame next to it, also when the seam lies
// inside a source frame and after a blank.
TEST_F(ExportCompositionTest, OverlayFollowsTheSeamsOfTheOutputTimeline) {
  auto e = MakeClip(30);
  ASSERT_NE(e, nullptr);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  // Frame i at i·33333 µs, midpoint 16666 µs later.
  // [0, 10f + 20000): frames 0..10, output [0, 11f).
  // [20f + 20000, 26f): frames 21..25, output [11f, 16f).
  // blank 2f + 5000: 2 frames at 30 fps, output [16f, 16f + 66667).
  // [5f, 8f): frames 5..7.
  opts.segments = {{0, 10 * kFrameUs + 20000},
                   {20 * kFrameUs + 20000, 26 * kFrameUs},
                   ExportRange::Blank(2 * kFrameUs + 5000),
                   {5 * kFrameUs, 8 * kFrameUs}};
  const int64_t seam1 = 11 * kFrameUs;
  const int64_t seam2 = 16 * kFrameUs;
  const int64_t seam3 = seam2 + 66667;
  ExportOverlaySpec onPiece;
  onPiece.imagePath = WritePng("ov_seam.png", 8, 8, 255, 255, 255, 255);
  onPiece.fromUs = seam1;
  onPiece.toUs = seam2;
  onPiece.x = 0.25;
  onPiece.y = 0.25;
  onPiece.w = 0.5;
  onPiece.h = 0.5;
  ExportOverlaySpec onBlank = onPiece;
  onBlank.fromUs = seam2;
  onBlank.toUs = seam3;
  opts.overlays = {onPiece, onBlank};
  const std::string path = TempPath("compose_overlay_seams.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  // Source index per output frame; -1 = black.
  const std::vector<int> src = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10,
                                21, 22, 23, 24, 25, -1, -1, 5,  6,  7};
  ASSERT_EQ(cap_.pts.size(), src.size());
  EXPECT_EQ(cap_.pts[11], seam1);
  EXPECT_EQ(cap_.pts[16], seam2);
  EXPECT_EQ(cap_.pts[18], seam3);
  for (size_t i = 0; i < src.size(); ++i) {
    const bool covered = i >= 11 && i < 18;
    const int frameY = src[i] < 0 ? 16 : FakeDecoderBackend::IdentityLuma(src[i]);
    EXPECT_EQ(cap_.probeY[i], covered ? 235 : frameY) << "output frame " << i;
  }
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, LateTrackAudioKeepsItsLeadingSilence) {
  RegisterBundledVideoSwDecoders();
  if (access(Fixture("av_audio_late.mp4").c_str(), F_OK) != 0) {
    GTEST_SKIP() << "fixture missing";
  }
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      Fixture("av_audio_late.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  VideoExportOptions opts;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  opts.segments = {{0, 1'000'000}};
  const std::string path = TempPath("compose_late.mkv");
  auto st = VideoExportSession::Run(e->id(), path, "mkv", opts, nullptr, nullptr);
  if (!st.ok && (st.errorCode == kErrSwDecoderDisabled ||
                 st.errorCode == kErrDecoderUnavailable)) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  // Audio starts at 0.5 s in the source, so it starts at 0.5 s in the output.
  EXPECT_LT(AudioLevel(path, 50'000, 400'000), 0.01);
  EXPECT_GT(AudioLevel(path, 600'000, 950'000), 0.05);
  unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

namespace {

/**
 * RMS of channel `channel` of the first audio stream in `[fromUs, toUs)`,
 * decoded with libavcodec (independent of the export pipeline).
 */
double ChannelRms(const std::string& path, int channel, int64_t fromUs, int64_t toUs) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return -1;
  avformat_find_stream_info(fmt, nullptr);
  const int si = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (si < 0) {
    avformat_close_input(&fmt);
    return -1;
  }
  AVStream* st = fmt->streams[si];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* dec = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(dec, st->codecpar);
  avcodec_open2(dec, codec, nullptr);
  AVPacket* pkt = av_packet_alloc();
  AVFrame* fr = av_frame_alloc();
  double sum = 0;
  int64_t n = 0;
  auto take = [&]() {
    while (avcodec_receive_frame(dec, fr) == 0) {
      if (channel >= fr->ch_layout.nb_channels) continue;
      const int64_t t0 = av_rescale_q(fr->pts, st->time_base, AVRational{1, 1000000});
      for (int i = 0; i < fr->nb_samples; ++i) {
        const int64_t t = t0 + static_cast<int64_t>(i) * 1000000 / fr->sample_rate;
        if (t < fromUs || t >= toUs) continue;
        float v = 0.f;
        if (fr->format == AV_SAMPLE_FMT_FLTP) {
          v = reinterpret_cast<const float*>(fr->data[channel])[i];
        } else if (fr->format == AV_SAMPLE_FMT_FLT) {
          v = reinterpret_cast<const float*>(fr->data[0])[i * fr->ch_layout.nb_channels + channel];
        }
        sum += static_cast<double>(v) * v;
        ++n;
      }
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == si) {
      avcodec_send_packet(dec, pkt);
      take();
    }
    av_packet_unref(pkt);
  }
  avcodec_send_packet(dec, nullptr);
  take();
  av_frame_free(&fr);
  av_packet_free(&pkt);
  avcodec_free_context(&dec);
  avformat_close_input(&fmt);
  return n > 0 ? std::sqrt(sum / static_cast<double>(n)) : -1;
}

double Db(double ratio) { return 20.0 * std::log10(ratio); }

std::string OfflineBuffer(const std::vector<float>& samples, int rate, int channels) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), rate,
                                             channels, &json, &code, &msg));
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

}  // namespace

TEST_F(ExportCompositionTest, StereoTrackAudioStaysStereo) {
  // E10: a stereo clip's own sound keeps both channels (it was downmixed).
  RegisterBundledVideoSwDecoders();
  if (access(Fixture("av_h264_aac.mp4").c_str(), F_OK) != 0) {
    GTEST_SKIP() << "fixture missing";
  }
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  for (const char* format : {"mp4", "mkv"}) {
    VideoExportOptions opts;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.segments = {{2'000'000, 3'000'000}, ExportRange::Blank(300'000), {500'000, 1'000'000}};
    const std::string path = TempPath(std::string("compose_stereo.") + format);
    auto st = VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
    if (!st.ok && (st.errorCode == kErrSwDecoderDisabled ||
                   st.errorCode == kErrDecoderUnavailable)) {
      VideoRegistry::Instance().Release(e->id());
      GTEST_SKIP() << "host libav has no H.264 decoder: " << st.errorMessage;
    }
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    const StreamFacts f = Probe(path);
    EXPECT_EQ(f.audioChannels, 2) << format;
    EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 1'800'000.0, 25'000.0) << format;
    EXPECT_GT(ChannelRms(path, 1, 100'000, 900'000), 0.02) << format << ": right channel";
    EXPECT_LT(ChannelRms(path, 0, 1'050'000, 1'250'000), 0.002) << format << ": blank";
    unlink(path.c_str());
  }
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportCompositionTest, StretchedMixClipsSetTheSoundTrackLength) {
  // One second of 440 Hz at 0.5x from 0.5 s sounds over [0.5, 2.5) s; at 2x
  // over [0.5, 1.0) s. The export reads the stretched sound like any mix (the
  // file's audio is as long as its 3 s picture).
  const int rate = 48000;
  std::vector<float> tone(static_cast<size_t>(rate));
  for (int i = 0; i < rate; ++i) {
    tone[static_cast<size_t>(i)] = 0.5f * static_cast<float>(std::sin(2 * M_PI * 440.0 * i / rate));
  }
  const std::string id = OfflineBuffer(tone, rate, 1);
  for (double speed : {0.5, 2.0}) {
    mix::MixPlan plan;
    plan.sampleRate = rate;
    plan.channels = 2;
    mix::Clip c;
    c.id = "t";
    c.source.ref = id;
    c.startUs = 500'000;
    c.speed = speed;
    plan.clips = {c};
    mix::SourceStore store(rate, 2, "/tmp");
    auto compiled = mix::PrepareMix(plan, &store, nullptr);
    ASSERT_TRUE(compiled.ok()) << compiled.status.errorMessage;
    ASSERT_EQ(compiled.value->frames, static_cast<int64_t>((0.5 + 1.0 / speed) * rate));
    auto e = MakeClip(90);
    VideoExportOptions opts;
    opts.audioSource = ExportAudioSource::Pcm;
    opts.audioPcm = std::make_shared<mix::MixPcmSource>(compiled.value);
    const std::string path = TempPath("compose_stretch.mp4");
    unlink(path.c_str());
    auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    const StreamFacts f = Probe(path);
    EXPECT_EQ(f.audioChannels, 2);
    EXPECT_LT(ChannelRms(path, 0, 100'000, 400'000), 0.01) << "before the clip, speed " << speed;
    EXPECT_GT(ChannelRms(path, 0, 600'000, 900'000), 0.15) << "inside, speed " << speed;
    const double later = ChannelRms(path, 0, 1'200'000, 1'500'000);
    if (speed < 1) {
      EXPECT_GT(later, 0.15) << "the slow clip is still sounding at 1.2 s";
    } else {
      EXPECT_LT(later, 0.01) << "the fast clip has ended by 1.2 s";
    }
    EXPECT_LT(ChannelRms(path, 0, 2'650'000, 2'900'000), 0.01) << "after the clip, speed " << speed;
    unlink(path.c_str());
    VideoRegistry::Instance().Release(e->id());
  }
  pa_release_buffer(id);
}

TEST_F(ExportCompositionTest, MixPlanBecomesTheSoundTrack) {
  // Stereo music (440 Hz left, 660 Hz right), a mono voice panned right at
  // [1, 2) s that ducks the music by 12 dB, and a muted range of the music.
  const int rate = 48000;
  const int64_t frames = 3 * rate;
  std::vector<float> music(static_cast<size_t>(frames) * 2);
  for (int64_t i = 0; i < frames; ++i) {
    music[static_cast<size_t>(i * 2)] = 0.5f * static_cast<float>(std::sin(2 * M_PI * 440.0 * i / rate));
    music[static_cast<size_t>(i * 2 + 1)] = 0.5f * static_cast<float>(std::sin(2 * M_PI * 660.0 * i / rate));
  }
  std::vector<float> voice(static_cast<size_t>(rate));
  for (int i = 0; i < rate; ++i) {
    voice[static_cast<size_t>(i)] = 0.4f * static_cast<float>(std::sin(2 * M_PI * 1000.0 * i / rate));
  }
  const std::string musicId = OfflineBuffer(music, rate, 2);
  const std::string voiceId = OfflineBuffer(voice, rate, 1);
  mix::MixPlan plan;
  plan.sampleRate = rate;
  plan.channels = 2;
  mix::Clip m;
  m.id = "music";
  m.source.ref = musicId;
  m.muteRanges = {{2'400'000, 2'600'000}};
  mix::Clip v;
  v.id = "voice";
  v.source.ref = voiceId;
  v.startUs = 1'000'000;
  v.pan = 1;
  plan.clips = {m, v};
  plan.ducking = {mix::Ducking{{0}, {1}, -12.0, 50'000, 100'000}};
  mix::SourceStore store(rate, 2, "/tmp");
  auto compiled = mix::PrepareMix(plan, &store, nullptr);
  ASSERT_TRUE(compiled.ok()) << compiled.status.errorMessage;

  for (const char* format : {"mp4", "webm"}) {
    auto e = MakeClip(90);
    VideoExportOptions opts;
    opts.audioSource = ExportAudioSource::Pcm;
    opts.audioPcm = std::make_shared<mix::MixPcmSource>(compiled.value);
    const std::string path = TempPath(std::string("compose_mix.") + format);
    unlink(path.c_str());
    auto st = VideoExportSession::Run(e->id(), path, format, opts, nullptr, nullptr);
    ASSERT_TRUE(st.ok) << format << " " << st.errorCode << " " << st.errorMessage;
    const StreamFacts f = Probe(path);
    EXPECT_EQ(f.audioChannels, 2) << format;
    EXPECT_NEAR(static_cast<double>(f.audioDurationUs), 3'000'000.0, 25'000.0) << format;
    const double full = 0.5 / std::sqrt(2.0);
    // Left holds only the music.
    EXPECT_NEAR(Db(ChannelRms(path, 0, 200'000, 900'000) / full), 0.0, 0.5) << format;
    EXPECT_NEAR(Db(ChannelRms(path, 0, 1'150'000, 1'950'000) / full), -12.0, 0.7)
        << format << ": ducked under the voice";
    EXPECT_NEAR(Db(ChannelRms(path, 0, 2'150'000, 2'380'000) / full), 0.0, 0.5)
        << format << ": released";
    EXPECT_LT(ChannelRms(path, 0, 2'420'000, 2'580'000), 0.01) << format << ": muted";
    // Right: the voice (pan +1, unity) over the ducked music.
    const double rightWant =
        std::sqrt(0.4 * 0.4 / 2 + (0.5 * 0.5 / 2) * std::pow(10.0, -12.0 / 10.0));
    EXPECT_NEAR(Db(ChannelRms(path, 1, 1'150'000, 1'950'000) / rightWant), 0.0, 0.5) << format;
    // MIX_EXPORT_KEEP=<dir> keeps the files for a check with ffprobe / ffmpeg.
    if (const char* keep = std::getenv("MIX_EXPORT_KEEP")) {
      std::ifstream in(path, std::ios::binary);
      std::ofstream kept(std::string(keep) + "/mix_export." + format, std::ios::binary);
      kept << in.rdbuf();
    }
    unlink(path.c_str());
    VideoRegistry::Instance().Release(e->id());
  }
  pa_release_buffer(musicId);
  pa_release_buffer(voiceId);
}
#endif
