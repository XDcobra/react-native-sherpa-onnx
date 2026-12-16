// AudioEncodeSession (saveAudioAsFile on Android and iOS) against the host
// FFmpeg. The muxer is chosen by name, so .m4a / .aac work with an FFmpeg that
// builds only the prebuilt muxer list (build the host FFmpeg with
// scripts/build-host-ffmpeg-minimal.sh to reproduce a device).

#include "AudioEncodeSession.h"
#include "FfmpegAudioMuxer.h"
#include "PaOfflineEntry.h"
#include "WavHeader.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace {

std::string TempPath(const std::string& name) {
  return std::string(::testing::TempDir()) + "/" + name;
}

/**
 * Encodes 1 s of a 440 Hz tone; returns the session error message ("" on success). `code`
 * receives the code of a failed create (`AudioEncodeSession::create` reports it apart).
 */
std::string EncodeTone(const std::string& path, const char* format, std::string* code = nullptr) {
  unlink(path.c_str());
  sherpa::AudioEncodeConfig config{};
  config.outputPath = path.c_str();
  config.formatHint = format;
  config.inputSampleRate = 48000;
  config.inputChannelCount = 1;
  std::atomic<bool> cancel{false};
  std::string error;
  std::string errorCode;
  auto session = sherpa::AudioEncodeSession::create(config, 48000, nullptr, cancel, error, errorCode);
  if (!session) {
    if (code) *code = errorCode;
    return error.empty() ? "create failed" : error;
  }
  std::vector<float> tone(48000);
  for (size_t i = 0; i < tone.size(); ++i) {
    tone[i] = 0.3f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 * i / 48000.0));
  }
  std::string err = session->feedChunk(tone.data(), static_cast<int>(tone.size()));
  if (!err.empty()) return err;
  return session->finish();
}

struct Probed {
  bool ok = false;
  std::string format;
  std::string majorBrand;
  std::string codec;
  double seconds = 0;
};

Probed Probe(const std::string& path) {
  Probed p;
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return p;
  avformat_find_stream_info(fmt, nullptr);
  p.ok = true;
  p.format = fmt->iformat->name;
  if (const AVDictionaryEntry* e = av_dict_get(fmt->metadata, "major_brand", nullptr, 0)) {
    p.majorBrand = e->value;
  }
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
      p.codec = avcodec_get_name(fmt->streams[i]->codecpar->codec_id);
    }
  }
  if (fmt->duration > 0) p.seconds = static_cast<double>(fmt->duration) / AV_TIME_BASE;
  avformat_close_input(&fmt);
  return p;
}

bool HasMuxer(const char* name) { return av_guess_format(name, nullptr, nullptr) != nullptr; }

}  // namespace

TEST(WavHeader, SizeMathClampsToWholeBlocksThatFitTheRiffHeader) {
  constexpr int64_t maxPayload = static_cast<int64_t>(UINT32_MAX) - 36;
  for (uint16_t align : {2, 4, 6, 8}) {
    const auto limit = static_cast<uint32_t>(maxPayload - maxPayload % align);
    EXPECT_EQ(so::WavDataSizeForHeader(limit, align), limit);
    EXPECT_EQ(so::WavDataSizeForHeader(limit + 1LL, align), limit);
    EXPECT_EQ(so::WavDataSizeForHeader(std::numeric_limits<int64_t>::max(), align), limit);
  }
  EXPECT_FALSE(so::WavDataSizeForHeader(-1, 2));
  EXPECT_FALSE(so::WavDataSizeForHeader(4, 0));
  EXPECT_FALSE(so::WavDataSizeForHeader(3, 2));
  EXPECT_FALSE(so::WavDataSizeForHeader(2, 4));
}

TEST(WavHeader, OddByteCountLeavesBothProvisionalHeadersIntact) {
  std::ostringstream stream;
  ASSERT_TRUE(so::WriteWavHeader(stream, 16000, 1, 32, 3));
  const auto emptyHeader = stream.str();
  EXPECT_FALSE(so::FinalizeWavHeader(stream, 3, 4));
  EXPECT_EQ(stream.str(), emptyHeader);

  const auto path = TempPath("wav_odd_byte_count.wav");
  FILE* file = std::fopen(path.c_str(), "w+b");
  ASSERT_NE(file, nullptr);
  EXPECT_TRUE(so::WriteWavHeader(file, 16000, 1, 16, 1));
  EXPECT_FALSE(so::FinalizeWavHeader(file, 3, 2));
  std::rewind(file);
  const auto header = so::ParseWavHeader(file);
  EXPECT_TRUE(header.valid);
  EXPECT_EQ(header.dataSize, 0);
  std::fclose(file);
  unlink(path.c_str());
}

TEST(AudioMuxer, FormatsMapToBuiltMuxers) {
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("m4a").muxer, "mp4");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("m4a").majorBrand, "M4A ");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("aac").muxer, "adts");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("opus").muxer, "ogg");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("ogg").muxer, "ogg");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("mkv").muxer, "matroska");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("webm").muxer, "webm");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("mp3").muxer, "mp3");
  EXPECT_STREQ(sherpa::AudioMuxerForFormat("flac").muxer, "flac");
  EXPECT_EQ(sherpa::AudioMuxerForFormat("unknown").muxer, nullptr);
  // Never the muxers the prebuilt FFmpeg does not have.
  for (const char* f : {"m4a", "opus", "ogg", "mkv", "webm", "mp3", "flac", "wav"}) {
    const char* m = sherpa::AudioMuxerForFormat(f).muxer;
    ASSERT_NE(m, nullptr) << f;
    EXPECT_STRNE(m, "ipod") << f;
    EXPECT_STRNE(m, "opus") << f;
  }
  std::printf("[ info ] host FFmpeg muxers: ipod=%d adts=%d mp4=%d ogg=%d opus=%d\n",
              HasMuxer("ipod"), HasMuxer("adts"), HasMuxer("mp4"), HasMuxer("ogg"),
              HasMuxer("opus"));
}

TEST(AudioEncodeSessionHost, M4aIsAnMp4WithTheM4aBrand) {
  const std::string path = TempPath("enc_session.m4a");
  const std::string err = EncodeTone(path, "m4a");
  ASSERT_EQ(err, "") << "m4a must work without the ipod muxer (ipod here: "
                     << HasMuxer("ipod") << ")";
  const Probed p = Probe(path);
  ASSERT_TRUE(p.ok);
  EXPECT_NE(p.format.find("mp4"), std::string::npos) << p.format;
  EXPECT_EQ(p.majorBrand, "M4A ");
  EXPECT_EQ(p.codec, "aac");
  EXPECT_NEAR(p.seconds, 1.0, 0.1);
  unlink(path.c_str());
}

TEST(AudioEncodeSessionHost, AacIsAdtsOrAClearError) {
  const std::string path = TempPath("enc_session.aac");
  std::string code;
  const std::string err = EncodeTone(path, "aac", &code);
  if (HasMuxer("adts")) {
    ASSERT_EQ(err, "");
    const Probed p = Probe(path);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.format, "aac");
    EXPECT_EQ(p.codec, "aac");
  } else {
    EXPECT_EQ(code, "ENCODE_FORMAT_UNSUPPORTED") << err;
    EXPECT_NE(err.find("adts"), std::string::npos) << err;
  }
  unlink(path.c_str());
}

TEST(AudioEncodeSessionHost, OpusIsOggAndFlacStillWorks) {
  if (avcodec_find_encoder_by_name("libopus") != nullptr) {
    const std::string opus = TempPath("enc_session.opus");
    ASSERT_EQ(EncodeTone(opus, "opus"), "");
    const Probed p = Probe(opus);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.format, "ogg");
    EXPECT_EQ(p.codec, "opus");
    unlink(opus.c_str());
  } else {
    std::printf("[ info ] no libopus encoder in this FFmpeg; opus case skipped\n");
  }
  const std::string flac = TempPath("enc_session.flac");
  ASSERT_EQ(EncodeTone(flac, "flac"), "");
  const Probed f = Probe(flac);
  ASSERT_TRUE(f.ok);
  EXPECT_EQ(f.codec, "flac");
  unlink(flac.c_str());
}

// A buffer maps a caller's file (a spool it adopted) and the caller saves the buffer to that
// same path: the encoder must not truncate the inode the buffer maps.
TEST(AudioEncodeSessionHost, SavingABufferOverTheFileItMapsKeepsTheBufferReadable) {
  for (const char* format : {"wav", "flac"}) {
    if (std::string(format) != "wav" && !HasMuxer(format)) continue;
    SCOPED_TRACE(format);
    const std::string path = TempPath(std::string("enc_own_spool_") + format);
    std::vector<float> tone(48000);
    for (size_t i = 0; i < tone.size(); ++i) {
      tone[i] = 0.3f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 * i / 48000.0));
    }
    {
      // 44 header bytes (as a WAV spool) + the samples.
      FILE* f = fopen(path.c_str(), "wb");
      ASSERT_NE(f, nullptr);
      std::vector<char> header(44, 0);
      fwrite(header.data(), 1, header.size(), f);
      fwrite(tone.data(), sizeof(float), tone.size(), f);
      fclose(f);
    }
    auto region = PaMmapRegion::mapFile(path, 44, false);
    ASSERT_NE(region, nullptr);
    ASSERT_EQ(region->numSamples(), 48000);
    struct stat before {};
    ASSERT_EQ(stat(path.c_str(), &before), 0);
    const size_t adoptedBefore = pa_adopted_files::size();

    sherpa::AudioEncodeConfig config{};
    config.outputPath = path.c_str();
    config.formatHint = format;
    config.inputSampleRate = 48000;
    config.inputChannelCount = 1;
    std::atomic<bool> cancel{false};
    std::string error;
    std::string errorCode;
    auto session = sherpa::AudioEncodeSession::create(config, 48000, nullptr, cancel, error, errorCode);
    ASSERT_NE(session, nullptr) << errorCode << ": " << error;
    // The encoder reads straight from the mapping while it writes to the same path.
    ASSERT_EQ(session->feedChunk(region->floatPtr(), region->numSamples()), "");
    ASSERT_EQ(session->finish(), "");

    struct stat after {};
    ASSERT_EQ(stat(path.c_str(), &after), 0);
    EXPECT_NE(before.st_ino, after.st_ino) << "the output is a new file";
    EXPECT_EQ(pa_adopted_files::size(), adoptedBefore) << "the mapping is still registered";
    for (size_t i = 0; i < 1000; ++i) ASSERT_FLOAT_EQ(region->floatPtr()[i], tone[i]);
    EXPECT_FALSE(region->sourceModified()) << "a new file at the path is not a change";
    const Probed p = Probe(path);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.codec, std::string(format) == "wav" ? "pcm_s16le" : "flac");
    region.reset();
    EXPECT_EQ(pa_adopted_files::size(), adoptedBefore - 1);
    unlink(path.c_str());
  }
}
