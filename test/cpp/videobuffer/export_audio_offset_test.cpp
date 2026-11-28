// Absolute audio position of exported clips.
//
// The fixtures carry a 2 ms 4 kHz click at every multiple of 100 ms of source
// time. A click that sits at source time t must sit at output time t - base,
// where base is the pts of the first exported frame, whichever container, codec
// or range was used and whether or not the source stream has encoder priming.
// The positions are measured the way a player sees them: the exported file is
// decoded with its edit list / skip-samples honoured and every sample is placed
// at its presentation time.

#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/AudioPacketReader.h"
#include "audio/FfmpegAudioDecoder.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

using namespace sherpa_onnx::video;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) {
  std::ifstream in(p);
  return in.good();
}

/** Mono samples of the first audio stream, placed at presentation time. */
struct Placed {
  int rate = 0;
  int64_t firstSample = 0;  // presentation index of samples[0]
  std::vector<float> samples;
};

bool DecodePlaced(const std::string& path, Placed* out) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    return false;
  }
  std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> hold(
      fmt, [](AVFormatContext* c) { avformat_close_input(&c); });
  if (avformat_find_stream_info(fmt, nullptr) < 0) {
    return false;
  }
  const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (ai < 0) {
    return false;
  }
  AVStream* st = fmt->streams[ai];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(ctx, st->codecpar);
  ctx->pkt_timebase = st->time_base;
  if (avcodec_open2(ctx, codec, nullptr) < 0) {
    avcodec_free_context(&ctx);
    return false;
  }
  const int rate = ctx->sample_rate;
  struct Frag {
    int64_t at;
    std::vector<float> s;
  };
  std::vector<Frag> frags;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  auto drain = [&]() {
    while (avcodec_receive_frame(ctx, frame) >= 0) {
      Frag f;
      f.at = frame->pts == AV_NOPTS_VALUE
                 ? (frags.empty() ? 0 : frags.back().at +
                                            static_cast<int64_t>(frags.back().s.size()))
                 : av_rescale_q(frame->pts, st->time_base, AVRational{1, rate});
      f.s.resize(static_cast<size_t>(frame->nb_samples));
      for (int i = 0; i < frame->nb_samples; ++i) {
        float v = 0.f;
        switch (frame->format) {
          case AV_SAMPLE_FMT_FLTP:
            v = reinterpret_cast<const float*>(frame->extended_data[0])[i];
            break;
          case AV_SAMPLE_FMT_FLT:
            v = reinterpret_cast<const float*>(frame->extended_data[0])
                    [i * frame->ch_layout.nb_channels];
            break;
          case AV_SAMPLE_FMT_S16:
            v = reinterpret_cast<const int16_t*>(frame->extended_data[0])
                    [i * frame->ch_layout.nb_channels] / 32768.f;
            break;
          case AV_SAMPLE_FMT_S16P:
            v = reinterpret_cast<const int16_t*>(frame->extended_data[0])[i] /
                32768.f;
            break;
          default:
            break;
        }
        f.s[static_cast<size_t>(i)] = v;
      }
      frags.push_back(std::move(f));
      av_frame_unref(frame);
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == ai) {
      avcodec_send_packet(ctx, pkt);
      drain();
    }
    av_packet_unref(pkt);
  }
  avcodec_send_packet(ctx, nullptr);
  drain();
  av_frame_free(&frame);
  av_packet_free(&pkt);
  avcodec_free_context(&ctx);
  if (frags.empty()) {
    return false;
  }
  // Only the first frame is placed by its pts. The following frames follow it
  // sample by sample: a Matroska pts is a whole number of milliseconds, and
  // placing every frame by it would put ±0.5 ms of container rounding into the
  // measurement of the samples.
  int64_t at = frags.front().at;
  out->rate = rate;
  out->firstSample = at;
  out->samples.clear();
  for (const auto& f : frags) {
    out->samples.insert(out->samples.end(), f.s.begin(), f.s.end());
  }
  return true;
}

/** Centre of energy (us) of every click, in presentation time. */
std::vector<double> ClickTimesUs(const Placed& p) {
  std::vector<double> clicks;
  const int gap = p.rate / 100;  // 10 ms of silence separates two clicks
  size_t i = 0;
  while (i < p.samples.size()) {
    if (std::fabs(p.samples[i]) < 0.2f) {
      ++i;
      continue;
    }
    size_t end = i;
    size_t last = i;
    while (end < p.samples.size() && end - last < static_cast<size_t>(gap)) {
      if (std::fabs(p.samples[end]) >= 0.2f) {
        last = end;
      }
      ++end;
    }
    double wsum = 0;
    double tsum = 0;
    const size_t from = i > 48 ? i - 48 : 0;
    const size_t to = std::min(p.samples.size(), last + 48);
    for (size_t k = from; k < to; ++k) {
      const double w = static_cast<double>(p.samples[k]) * p.samples[k];
      wsum += w;
      tsum += w * static_cast<double>(p.firstSample + static_cast<int64_t>(k));
    }
    if (wsum > 0) {
      clicks.push_back(tsum / wsum * 1e6 / p.rate);
    }
    i = last + 1;
  }
  return clicks;
}


/** Presentation times (us) of the source's video frames, ascending. */
std::vector<int64_t> VideoPtsUs(const std::string& path) {
  std::vector<int64_t> pts;
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    return pts;
  }
  std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> hold(
      fmt, [](AVFormatContext* c) { avformat_close_input(&c); });
  if (avformat_find_stream_info(fmt, nullptr) < 0) {
    return pts;
  }
  const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (vi < 0) {
    return pts;
  }
  AVPacket* pkt = av_packet_alloc();
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == vi && pkt->pts != AV_NOPTS_VALUE) {
      pts.push_back(av_rescale_q(pkt->pts, fmt->streams[vi]->time_base,
                                 AVRational{1, 1000000}));
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  std::sort(pts.begin(), pts.end());
  return pts;
}

/** Range rule of exportVideo: the first frame whose midpoint is >= fromUs. */
double FirstExportedFrameUs(const std::vector<int64_t>& pts, int64_t fromUs) {
  for (size_t i = 0; i < pts.size(); ++i) {
    const int64_t dur = i + 1 < pts.size() ? pts[i + 1] - pts[i]
                                           : pts[i] - pts[i - 1];
    if (pts[i] + dur / 2 >= fromUs) {
      return static_cast<double>(pts[i]);
    }
  }
  return 0;
}

class ExportAudioOffsetTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([]() {
      return std::unique_ptr<EncoderBackend>(new FakeEncoder());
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

  /**
   * Exports [fromUs, toUs) of `fixture` as `format` and checks every click of
   * the source that lies inside the range against the output, absolutely.
   * `bufferId`: a buffer made from `fixture` to export instead of the file.
   */
  void ExpectClicksAt(const char* fixture, const std::string& format,
                      int64_t fromUs, int64_t toUs, bool nominal = true,
                      const std::string& bufferId = "") {
    const std::string src = Fixture(fixture);
    if (!Exists(src)) {
      GTEST_SKIP() << "missing " << fixture;
    }
    Placed ref;
    ASSERT_TRUE(DecodePlaced(src, &ref));
    const auto srcClicks = ClickTimesUs(ref);
    ASSERT_EQ(srcClicks.size(), 30u) << "source clicks";
    for (size_t k = 0; nominal && k < srcClicks.size(); ++k) {
      // 2 ms click: its centre of energy is about 1 ms after the nominal time.
      EXPECT_NEAR(srcClicks[k], k * 100000.0 + 1000.0, 2000.0)
          << "source click " << k;
    }

    MemoryBudget::Instance().SetLimitBytes(
        MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
    std::string id = bufferId;
    if (id.empty()) {
      auto opened = VideoRegistry::Instance().CreateOfflineFromFile(src);
      ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
      id = opened.value->id();
    }
    const std::string path = std::string(::testing::TempDir()) +
                             "sherpa_export_audio_offset." + format;
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    // The clip's own sound is exported by default.
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    opts.fromUs = fromUs;
    opts.toUs = toUs;
    auto st = VideoExportSession::Run(id, path, format, opts, nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) {
      VideoRegistry::Instance().Release(id);
      GTEST_SKIP() << "no software decoder";
    }
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    VideoRegistry::Instance().Release(id);

    Placed got;
    ASSERT_TRUE(DecodePlaced(path, &got)) << "exported file has no audio";
    unlink(path.c_str());
    const auto outClicks = ClickTimesUs(got);

    // The output starts at the first exported frame, which is also output 0.
    const double baseUs = FirstExportedFrameUs(VideoPtsUs(src), fromUs);
    const double endUs = toUs < 0 ? 3e6 : static_cast<double>(toUs);
    int expected = 0;
    for (size_t k = 0; k < srcClicks.size(); ++k) {
      // The truth is the nominal time where the fixture has one; a Matroska
      // source's own pts are whole milliseconds, which is too coarse to be the
      // reference for a 1 ms bound.
      const double t = nominal ? k * 100000.0 + 1000.0 : srcClicks[k];
      if (t < baseUs + 10000 || t > endUs - 10000) {
        continue;
      }
      ++expected;
      const double want = t - baseUs;
      double best = 1e12;
      for (double o : outClicks) {
        if (std::fabs(o - want) < std::fabs(best)) {
          best = o - want;
        }
      }
      EXPECT_LT(std::fabs(best), 1000.0)
          << fixture << " -> " << format << " click at source "
          << t / 1000 << " ms expected at " << want / 1000
          << " ms, off by " << best << " us";
    }
    EXPECT_GT(expected, 0);
    // No click may appear that the source did not have in the range.
    EXPECT_NEAR(static_cast<double>(outClicks.size()), expected, 2.0);
  }
};

}  // namespace

// AAC from ffmpeg's native encoder: first packet pts -1024, initial_padding 1024
TEST_F(ExportAudioOffsetTest, AacPrimedWholeClipToMp4) {
  ExpectClicksAt("av_clicks_aac.mp4", "mp4", 0, -1);
}
TEST_F(ExportAudioOffsetTest, AacPrimedWholeClipToMkv) {
  ExpectClicksAt("av_clicks_aac.mp4", "mkv", 0, -1);
}
TEST_F(ExportAudioOffsetTest, AacPrimedRangeToMp4) {
  ExpectClicksAt("av_clicks_aac.mp4", "mp4", 1000000, 2000000);
}
TEST_F(ExportAudioOffsetTest, AacPrimedRangeToMkv) {
  ExpectClicksAt("av_clicks_aac.mp4", "mkv", 1500000, -1);
}
// AAC from the Apple encoder (an iPhone): priming 2112 samples = two packets and 64
TEST_F(ExportAudioOffsetTest, AacAppleWholeClipToMp4) {
  ExpectClicksAt("av_clicks_aac_at.mp4", "mp4", 0, -1);
}
TEST_F(ExportAudioOffsetTest, AacAppleRangeToMkv) {
  ExpectClicksAt("av_clicks_aac_at.mp4", "mkv", 1000000, 2000000);
}
// AAC as a phone records it: no priming metadata, first packet at pts 0. A
// player hears the clicks about 21 ms after their nominal time; the export
// keeps the clicks where the source player puts them.
TEST_F(ExportAudioOffsetTest, AacUnprimedWholeClipToMp4) {
  ExpectClicksAt("av_clicks_aac_noedit.mp4", "mp4", 0, -1, false);
}
TEST_F(ExportAudioOffsetTest, AacUnprimedRangeToMkv) {
  ExpectClicksAt("av_clicks_aac_noedit.mp4", "mkv", 1000000, 2000000, false);
}
// Opus (pre-skip 312) in Matroska
TEST_F(ExportAudioOffsetTest, OpusWholeClipToMp4) {
  ExpectClicksAt("av_clicks_opus.mkv", "mp4", 0, -1);
}
TEST_F(ExportAudioOffsetTest, OpusRangeToMkv) {
  ExpectClicksAt("av_clicks_opus.mkv", "mkv", 1000000, 2000000);
}
// MP3 (priming 1105, not a multiple of the frame size)
TEST_F(ExportAudioOffsetTest, Mp3WholeClipToMp4) {
  ExpectClicksAt("av_clicks_mp3.mkv", "mp4", 0, -1);
}
TEST_F(ExportAudioOffsetTest, Mp3RangeToMkv) {
  ExpectClicksAt("av_clicks_mp3.mp4", "mkv", 1500000, -1);
}

// The decoder itself: the first sample it returns is at the time the container
// gives it, not at the pts of the packet that carried the priming.
// A finished live buffer whose spool kept only the last part of the clip (its
// first audio dropped): the export of what it holds has the sound, each click at
// its place. The sound it holds starts a little after its oldest frame (the
// packets around that frame went with the older segment), so the output's sound
// starts that much after the picture.
TEST_F(ExportAudioOffsetTest, ACappedLiveBufferExportsTheSoundItHolds) {
  const std::string src = Fixture("av_clicks_aac.mp4");
  if (!Exists(src)) GTEST_SKIP() << "missing fixture";
  for (const char* format : {"mp4", "mkv"}) {
    LiveVideoOptions lo;
    lo.ringUs = 1000000;
    lo.spool.mode = SpoolRetentionMode::MaxSeconds;
    lo.spool.maxSeconds = 1;
    auto created = VideoRegistry::Instance().CreateLive(lo);
    ASSERT_TRUE(created.ok());
    LiveIngestOptions ingest;
    ingest.includeAudio = true;
    ASSERT_TRUE(LiveIngest::Run(src, created.value.get(), ingest).ok);
    ASSERT_TRUE(created.value->Finish().ok);
    const auto info = created.value->Info();
    ASSERT_GT(info.seekableRange.startUs, 0) << "the spool dropped the start";
    // The export releases the buffer.
    ExpectClicksAt("av_clicks_aac.mp4", format, info.seekableRange.startUs, -1, true,
                   created.value->id());
    if (HasFatalFailure()) return;
  }
}

namespace {

/** A finished live buffer whose spool kept only the last second of the clip. */
std::shared_ptr<LiveVideoEntry> CappedLiveBuffer(const std::string& src) {
  LiveVideoOptions lo;
  lo.ringUs = 1000000;
  lo.spool.mode = SpoolRetentionMode::MaxSeconds;
  lo.spool.maxSeconds = 1;
  auto created = VideoRegistry::Instance().CreateLive(lo);
  if (!created.ok()) return nullptr;
  LiveIngestOptions ingest;
  ingest.includeAudio = true;
  if (!LiveIngest::Run(src, created.value.get(), ingest).ok) return nullptr;
  if (!created.value->Finish().ok) return nullptr;
  return created.value;
}

double ContainerDurationUs(const std::string& path) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return -1;
  avformat_find_stream_info(fmt, nullptr);
  const double d = static_cast<double>(fmt->duration);
  avformat_close_input(&fmt);
  return d;
}

}  // namespace

// No fromUs: the range starts at the seekable start (the documented default),
// not at the timeline's start, which still lists the frames the spool dropped.
TEST_F(ExportAudioOffsetTest, TheDefaultRangeOfACappedLiveBufferStartsAtItsSeekableStart) {
  const std::string src = Fixture("av_clicks_aac.mp4");
  if (!Exists(src)) GTEST_SKIP() << "missing fixture";
  MemoryBudget::Instance().SetLimitBytes(
      MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
  double dur[2] = {0, 0};
  for (int explicitFrom = 0; explicitFrom < 2; ++explicitFrom) {
    auto live = CappedLiveBuffer(src);
    ASSERT_TRUE(live);
    const auto info = live->Info();
    ASSERT_GT(info.seekableRange.startUs, 0) << "the spool dropped the start";
    const std::string path = std::string(::testing::TempDir()) + "sherpa_export_default_range.mp4";
    unlink(path.c_str());
    VideoExportOptions opts;  // fromUs and toUs left at their defaults
    opts.bitrate = 500000;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    if (explicitFrom) opts.fromUs = info.seekableRange.startUs;
    auto st = VideoExportSession::Run(live->id(), path, "mp4", opts, nullptr, nullptr);
    VideoRegistry::Instance().Release(live->id());
    if (!st.ok && st.errorCode == kErrSwDecoderDisabled) GTEST_SKIP() << "no software decoder";
    ASSERT_TRUE(st.ok) << (explicitFrom ? "explicit" : "default") << " " << st.errorCode << " "
                       << st.errorMessage;
    dur[explicitFrom] = ContainerDurationUs(path);
    unlink(path.c_str());
  }
  EXPECT_GT(dur[0], 0.0);
  EXPECT_NEAR(dur[0], dur[1], 1000.0) << "default range = explicit seekable start";
}

// A range that starts before the seekable start asks for frames the buffer no
// longer holds: VIDEO_FRAME_EVICTED up front, naming the seekable start.
TEST_F(ExportAudioOffsetTest, ARangeBelowTheSeekableStartOfACappedLiveBufferIsEvicted) {
  const std::string src = Fixture("av_clicks_aac.mp4");
  if (!Exists(src)) GTEST_SKIP() << "missing fixture";
  MemoryBudget::Instance().SetLimitBytes(
      MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
  auto live = CappedLiveBuffer(src);
  ASSERT_TRUE(live);
  const auto info = live->Info();
  ASSERT_GT(info.seekableRange.startUs, 0);
  const std::string path = std::string(::testing::TempDir()) + "sherpa_export_evicted_range.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.bitrate = 500000;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  opts.fromUs = 0;
  auto st = VideoExportSession::Run(live->id(), path, "mp4", opts, nullptr, nullptr);
  VideoRegistry::Instance().Release(live->id());
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrFrameEvicted);
  EXPECT_NE(st.errorMessage.find("seekable"), std::string::npos) << st.errorMessage;
  unlink(path.c_str());

  // A range that ends before the seekable start holds no frame at all: the same code, also
  // without a fromUs.
  auto again = CappedLiveBuffer(src);
  ASSERT_TRUE(again);
  VideoExportOptions endsBefore;
  endsBefore.bitrate = 500000;
  endsBefore.decodePolicy = sherpa_onnx::codec::Policy::Software;
  endsBefore.toUs = info.seekableRange.startUs;
  auto st2 = VideoExportSession::Run(again->id(), path, "mp4", endsBefore, nullptr, nullptr);
  VideoRegistry::Instance().Release(again->id());
  EXPECT_FALSE(st2.ok);
  EXPECT_EQ(st2.errorCode, kErrFrameEvicted) << st2.errorMessage;
  unlink(path.c_str());
}

// Audio that starts after the picture (an MP4 whose audio stream starts at 0.5 s):
// the export keeps its sound at its time, it does not move it to the picture's
// start.
TEST_F(ExportAudioOffsetTest, LateAudioKeepsItsStart) {
  const std::string src = Fixture("av_audio_late.mp4");
  if (!Exists(src)) GTEST_SKIP() << "missing fixture";
  Placed ref;
  ASSERT_TRUE(DecodePlaced(src, &ref));
  auto firstLoudUs = [](const Placed& p) {
    for (size_t i = 0; i < p.samples.size(); ++i) {
      if (std::fabs(p.samples[i]) >= 0.1f) {
        return (static_cast<double>(p.firstSample) + static_cast<double>(i)) * 1e6 / p.rate;
      }
    }
    return -1.0;
  };
  const double srcUs = firstLoudUs(ref);
  ASSERT_GT(srcUs, 400000.0);
  MemoryBudget::Instance().SetLimitBytes(
      MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
  for (const char* format : {"mp4", "mkv"}) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(src);
    ASSERT_TRUE(opened.ok());
    const std::string path = std::string(::testing::TempDir()) + "sherpa_export_late." + format;
    unlink(path.c_str());
    VideoExportOptions opts;
    opts.bitrate = 500000;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    auto st = VideoExportSession::Run(opened.value->id(), path, format, opts, nullptr, nullptr);
    VideoRegistry::Instance().Release(opened.value->id());
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    Placed got;
    ASSERT_TRUE(DecodePlaced(path, &got)) << format << " has no audio";
    unlink(path.c_str());
    EXPECT_NEAR(firstLoudUs(got), srcUs, 1000.0) << format;
  }
}

TEST(AudioDecodeAbsolute, FirstSampleAfterPrimingIsAtItsPresentationTime) {
  const std::string src = Fixture("av_clicks_aac.mp4");
  if (!Exists(src)) {
    GTEST_SKIP() << "missing fixture";
  }
  auto opened = OfflineVideoEntry::OpenFile(src, "/tmp");
  ASSERT_TRUE(opened.ok());
  AudioPacketReader reader(opened.value);
  ASSERT_TRUE(reader.SeekTo(0).ok);
  FfmpegAudioDecoder dec;
  ASSERT_TRUE(dec.Configure(*opened.value->audioTrack()).ok);
  PcmChunk chunk;
  int64_t first = INT64_MIN;
  for (int i = 0; i < 4 && first == INT64_MIN; ++i) {
    auto pkt = reader.Next(0);
    ASSERT_TRUE(pkt.ok());
    ASSERT_TRUE(dec.Submit(pkt.value).ok);
    if (dec.Receive(&chunk)) {
      first = chunk.ptsUs;
      dec.ReturnChunk(&chunk);
    }
  }
  ASSERT_NE(first, INT64_MIN);
  EXPECT_NEAR(static_cast<double>(first), 0.0, 100.0);
}

// A segment of the buffer's own clip that starts before the seekable start of a
// capped live buffer asks for frames it dropped: VIDEO_FRAME_EVICTED up front,
// naming the seekable start, as the single range does.
TEST_F(ExportAudioOffsetTest, ASegmentBelowTheSeekableStartOfACappedLiveBufferIsEvicted) {
  const std::string src = Fixture("av_clicks_aac.mp4");
  if (!Exists(src)) GTEST_SKIP() << "missing fixture";
  MemoryBudget::Instance().SetLimitBytes(
      MemoryBudget::DefaultDecodedLimit(VideoRamClass::High));
  auto live = CappedLiveBuffer(src);
  ASSERT_TRUE(live);
  const auto info = live->Info();
  const int64_t seekable = info.seekableRange.startUs;
  ASSERT_GT(seekable, 0) << "the spool dropped the start";
  const std::string path = std::string(::testing::TempDir()) + "sherpa_export_evicted_segment.mp4";
  unlink(path.c_str());
  VideoExportOptions opts;
  opts.bitrate = 500000;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  ExportRange below;
  below.fromUs = seekable - 500000;
  below.toUs = seekable + 500000;
  opts.segments = {below};
  auto st = VideoExportSession::Run(live->id(), path, "mp4", opts, nullptr, nullptr);
  VideoRegistry::Instance().Release(live->id());
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrFrameEvicted) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("seekable"), std::string::npos) << st.errorMessage;
  EXPECT_NE(access(path.c_str(), F_OK), 0) << "no output for a rejected range";
  unlink(path.c_str());
}
