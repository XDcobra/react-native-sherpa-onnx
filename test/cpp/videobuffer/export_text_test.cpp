// exportVideo text tracks: subtitle streams per container (mov_text, subrip,
// ass, webvtt), language / title / default, cue timing and text.
// With SHERPA_S4_OUT=<dir> the files are kept there (sample files for players).

#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "encode/EncoderBackend.h"
#include "encode/ExportText.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"
#include "synth.h"

#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}
#endif

using namespace sherpa_onnx::video;
using sherpa_onnx::video::test::FillIpp;

TEST(ExportTextCodec, ContainerRules) {
  EXPECT_EQ(DefaultTextCodecFor("mp4"), ExportTextCodec::MovText);
  EXPECT_EQ(DefaultTextCodecFor("mov"), ExportTextCodec::MovText);
  EXPECT_EQ(DefaultTextCodecFor("mkv"), ExportTextCodec::Subrip);
  EXPECT_EQ(DefaultTextCodecFor("webm"), ExportTextCodec::WebVtt);
  EXPECT_TRUE(ContainerSupportsTextCodec("mkv", ExportTextCodec::Ass));
  EXPECT_TRUE(ContainerSupportsTextCodec("mkv", ExportTextCodec::WebVtt));
  EXPECT_FALSE(ContainerSupportsTextCodec("mp4", ExportTextCodec::Subrip));
  EXPECT_FALSE(ContainerSupportsTextCodec("webm", ExportTextCodec::Subrip));
  EXPECT_FALSE(ContainerSupportsTextCodec("mkv", ExportTextCodec::MovText));
  EXPECT_EQ(ContainerLanguageCode("mov", "deu"), "ger");
  EXPECT_EQ(ContainerLanguageCode("mov", "eng"), "eng");
  EXPECT_EQ(ContainerLanguageCode("mp4", "deu"), "deu");
  ExportTextCodec c;
  EXPECT_TRUE(ExportTextCodecFromName("webvtt", &c));
  EXPECT_EQ(c, ExportTextCodec::WebVtt);
  EXPECT_FALSE(ExportTextCodecFromName("srt", &c));
}

#ifdef HAVE_FFMPEG
namespace {

constexpr int64_t kFrameUs = 33333;

class ExportTextTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RegisterDecoderFactory([]() {
      return std::unique_ptr<DecoderBackend>(new FakeDecoderBackend());
    });
    RegisterEncoderFactory([]() { return std::unique_ptr<EncoderBackend>(new FakeEncoder()); });
    RegisterFakeDecoderProvidersForTest();
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, 1);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(2LL * 1024 * 1024 * 1024);
  }
  void TearDown() override {
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }
  std::string OutPath(const std::string& name) {
    const char* keep = std::getenv("SHERPA_S4_OUT");
    return std::string(keep ? keep : ::testing::TempDir()) + "/" + name;
  }
  bool Keep() const { return std::getenv("SHERPA_S4_OUT") != nullptr; }
};

ExportTextTrackSpec Track(ExportTextCodec codec, const char* lang, const char* title,
                          bool isDefault) {
  ExportTextTrackSpec t;
  t.codec = codec;
  t.language = lang;
  t.title = title;
  t.isDefault = isDefault;
  t.cues = {{100'000, 400'000, std::string(lang) == "deu" ? "Hallo Welt" : "Hello world"},
            {500'000, 900'000, "Zeile eins\nZeile zwei"}};
  return t;
}

struct SubStream {
  AVCodecID codec = AV_CODEC_ID_NONE;
  std::string language;
  std::string title;
  bool isDefault = false;
  std::vector<int64_t> ptsUs;
  std::vector<int64_t> durUs;
  std::vector<std::string> text;
};

std::vector<SubStream> ReadSubtitles(const std::string& path) {
  std::vector<SubStream> out;
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return out;
  avformat_find_stream_info(fmt, nullptr);
  std::vector<int> index(fmt->nb_streams, -1);
  std::vector<AVCodecContext*> decs(fmt->nb_streams, nullptr);
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    AVStream* s = fmt->streams[i];
    if (s->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
    SubStream ss;
    ss.codec = s->codecpar->codec_id;
    if (auto* e = av_dict_get(s->metadata, "language", nullptr, 0)) ss.language = e->value;
    if (auto* e = av_dict_get(s->metadata, "title", nullptr, 0)) ss.title = e->value;
    ss.isDefault = (s->disposition & AV_DISPOSITION_DEFAULT) != 0;
    index[i] = static_cast<int>(out.size());
    out.push_back(ss);
    if (const AVCodec* d = avcodec_find_decoder(s->codecpar->codec_id)) {
      decs[i] = avcodec_alloc_context3(d);
      avcodec_parameters_to_context(decs[i], s->codecpar);
      avcodec_open2(decs[i], d, nullptr);
    }
  }
  AVPacket* pkt = av_packet_alloc();
  while (av_read_frame(fmt, pkt) >= 0) {
    const int k = index[pkt->stream_index];
    // tx3g fills gaps between cues with empty samples (2-byte zero length).
    const bool emptyTx3g = out.size() > 0 && k >= 0 && out[k].codec == AV_CODEC_ID_MOV_TEXT &&
                           pkt->size <= 2;
    if (k >= 0 && !emptyTx3g) {
      AVStream* s = fmt->streams[pkt->stream_index];
      out[k].ptsUs.push_back(av_rescale_q(pkt->pts, s->time_base, AVRational{1, 1000000}));
      out[k].durUs.push_back(av_rescale_q(pkt->duration, s->time_base, AVRational{1, 1000000}));
      std::string text;
      if (AVCodecContext* d = decs[pkt->stream_index]) {
        AVSubtitle sub{};
        int got = 0;
        if (avcodec_decode_subtitle2(d, &sub, &got, pkt) >= 0 && got) {
          for (unsigned r = 0; r < sub.num_rects; ++r) {
            if (sub.rects[r]->ass) text += sub.rects[r]->ass;
          }
          avsubtitle_free(&sub);
        }
      }
      out[k].text.push_back(text);
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  for (auto* d : decs) {
    if (d) avcodec_free_context(&d);
  }
  avformat_close_input(&fmt);
  return out;
}

/** Default flag of the first video stream as the demuxer reads it back. */
bool VideoIsDefault(const std::string& path) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
  avformat_find_stream_info(fmt, nullptr);
  bool isDefault = false;
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      isDefault = (fmt->streams[i]->disposition & AV_DISPOSITION_DEFAULT) != 0;
      break;
    }
  }
  avformat_close_input(&fmt);
  return isDefault;
}

}  // namespace

TEST_F(ExportTextTest, SubtitleStreamsInEveryContainer) {
  struct Case {
    const char* format;
    std::vector<ExportTextCodec> codecs;
    std::vector<AVCodecID> ids;
  };
  const std::vector<Case> cases = {
      {"mp4", {ExportTextCodec::MovText, ExportTextCodec::MovText},
       {AV_CODEC_ID_MOV_TEXT, AV_CODEC_ID_MOV_TEXT}},
      {"mov", {ExportTextCodec::MovText, ExportTextCodec::MovText},
       {AV_CODEC_ID_MOV_TEXT, AV_CODEC_ID_MOV_TEXT}},
      {"mkv", {ExportTextCodec::Subrip, ExportTextCodec::Ass},
       {AV_CODEC_ID_SUBRIP, AV_CODEC_ID_ASS}},
      {"webm", {ExportTextCodec::WebVtt, ExportTextCodec::WebVtt},
       {AV_CODEC_ID_WEBVTT, AV_CODEC_ID_WEBVTT}},
  };
  for (const auto& c : cases) {
    auto src = std::make_unique<MemoryPacketSource>();
    FillIpp(src.get(), 30, 3, false);
    auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
    VideoExportOptions opts;
    opts.audioSource = ExportAudioSource::None;
    if (std::string(c.format) == "webm") opts.codec = VideoCodec::H264;
    opts.textTracks = {Track(c.codecs[0], "deu", "Deutsch", true),
                       Track(c.codecs[1], "eng", "English", false)};
    const std::string path = OutPath(std::string("text_tracks.") + c.format);
    unlink(path.c_str());
    auto st = VideoExportSession::Run(e->id(), path, c.format, opts, nullptr, nullptr);
    if (!st.ok && st.errorCode == kErrEncoderUnavailable) {
      VideoRegistry::Instance().Release(e->id());
      GTEST_SKIP() << "host libav lacks a subtitle encoder: " << st.errorMessage;
    }
    ASSERT_TRUE(st.ok) << c.format << " " << st.errorCode << " " << st.errorMessage;

    const auto subs = ReadSubtitles(path);
    ASSERT_EQ(subs.size(), 2u) << c.format;
    for (size_t k = 0; k < 2; ++k) {
      EXPECT_EQ(subs[k].codec, c.ids[k]) << c.format;
      // QuickTime keeps Macintosh language codes: German comes back as ISO 639-2/B.
      const bool mov = std::string(c.format) == "mov";
      EXPECT_EQ(subs[k].language, k == 0 ? (mov ? "ger" : "deu") : "eng") << c.format;
      ASSERT_EQ(subs[k].ptsUs.size(), 2u) << c.format << " cues";
      EXPECT_NEAR(subs[k].ptsUs[0], 100'000, 1'000) << c.format;
      EXPECT_NEAR(subs[k].durUs[0], 300'000, 1'000) << c.format;
      EXPECT_NEAR(subs[k].ptsUs[1], 500'000, 1'000) << c.format;
      EXPECT_NE(subs[k].text[0].find(k == 0 ? "Hallo Welt" : "Hello world"), std::string::npos)
          << c.format << " text=" << subs[k].text[0];
      EXPECT_NE(subs[k].text[1].find("Zeile eins"), std::string::npos)
          << c.format << " text=" << subs[k].text[1];
    }
    EXPECT_TRUE(subs[0].isDefault) << c.format;
    EXPECT_FALSE(subs[1].isDefault) << c.format;
    EXPECT_TRUE(VideoIsDefault(path)) << c.format << ": the video track is the default one";
    if (std::string(c.format) == "mkv" || std::string(c.format) == "webm") {
      EXPECT_EQ(subs[0].title, "Deutsch") << c.format;
    }
    if (!Keep()) unlink(path.c_str());
    VideoRegistry::Instance().Release(e->id());
  }
}

TEST_F(ExportTextTest, MovTextCutsOverlapsAndDropsCuesPastTheEnd) {
  auto src = std::make_unique<MemoryPacketSource>();
  FillIpp(src.get(), 30, 3, false);
  auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  ExportTextTrackSpec t;
  t.codec = ExportTextCodec::MovText;
  t.cues = {{0, 600'000, "A"}, {400'000, 700'000, "B"}, {5'000'000, 6'000'000, "late"}};
  opts.textTracks = {t};
  const std::string path = OutPath("text_overlap.mp4");
  auto st = VideoExportSession::Run(e->id(), path, "mp4", opts, nullptr, nullptr);
  if (!st.ok && st.errorCode == kErrEncoderUnavailable) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorMessage;
  const auto subs = ReadSubtitles(path);
  ASSERT_EQ(subs.size(), 1u);
  ASSERT_GE(subs[0].ptsUs.size(), 2u);
  EXPECT_NEAR(subs[0].ptsUs[0], 0, 1'000);
  EXPECT_LE(subs[0].ptsUs[0] + subs[0].durUs[0], 400'000 + 1'000) << "A ends where B starts";
  for (const auto& txt : subs[0].text) {
    EXPECT_EQ(txt.find("late"), std::string::npos) << "cue after the end dropped";
  }
  if (!Keep()) unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}

TEST_F(ExportTextTest, CodecNotAllowedInContainer) {
  auto src = std::make_unique<MemoryPacketSource>();
  FillIpp(src.get(), 10, 3, false);
  auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  VideoExportOptions opts;
  ExportTextTrackSpec t;
  t.codec = ExportTextCodec::Subrip;
  t.cues = {{0, 100'000, "x"}};
  opts.textTracks = {t};
  auto st = VideoExportSession::Run(e->id(), OutPath("bad.mp4"), "mp4", opts, nullptr, nullptr);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  VideoRegistry::Instance().Release(e->id());
}
#endif

TEST_F(ExportTextTest, CueOnABlankIsKept) {
  // 30-frame clip (1 s): half a second of it, then 1 s of black. A cue that
  // lies in the black and past the clip's own length is on the output
  // timeline (1.5 s long), so it is written.
  auto src = std::make_unique<MemoryPacketSource>();
  FillIpp(src.get(), 30, 3, false);
  auto e = VideoRegistry::Instance().CreateOfflineFromPackets(std::move(src));
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.segments = {{0, 15 * 33333}, ExportRange::Blank(1'000'000)};
  ExportTextTrackSpec t;
  t.codec = ExportTextCodec::Subrip;
  t.cues = {{700'000, 1'300'000, "Auf Schwarz"}};
  opts.textTracks = {t};
  const std::string path = OutPath("text_on_blank.mkv");
  auto st = VideoExportSession::Run(e->id(), path, "mkv", opts, nullptr, nullptr);
  if (!st.ok && st.errorCode == kErrEncoderUnavailable) {
    VideoRegistry::Instance().Release(e->id());
    GTEST_SKIP() << st.errorMessage;
  }
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  const auto subs = ReadSubtitles(path);
  ASSERT_EQ(subs.size(), 1u);
  ASSERT_EQ(subs[0].ptsUs.size(), 1u);
  EXPECT_NEAR(subs[0].ptsUs[0], 700'000, 1'000);
  EXPECT_NEAR(subs[0].durUs[0], 600'000, 1'000);
  EXPECT_NE(subs[0].text[0].find("Auf Schwarz"), std::string::npos) << subs[0].text[0];
  if (!Keep()) unlink(path.c_str());
  VideoRegistry::Instance().Release(e->id());
}
