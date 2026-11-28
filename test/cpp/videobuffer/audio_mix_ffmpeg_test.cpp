// Native mixer with FFmpeg: mixed sample rates through the band-limited
// resampler, video audio tracks as sources (stereo kept), and the export's
// track sound as a mix, checked sample for sample against the piece-by-piece
// extraction it replaced.

#include "AudioRegistry.h"
#include "OfflineVideoEntry.h"
#include "PaResample.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "encode/ExportPlan.h"
#include "mix/AudioMixer.h"
#include "mix/MixBridge.h"
#include "mix/MixPlan.h"
#include "mix/MixFileDecode.h"
#include "mix/MixRender.h"
#include "mix/MixSource.h"
#include "preview/AudioFeeder.h"
#include "preview/PreviewPlayer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::mix;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

std::string Buffer(const std::vector<float>& samples, int rate, int channels = 1) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), rate,
                                             channels, &json, &code, &msg))
      << code << " " << msg;
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

std::vector<float> Sine(int64_t frames, double hz, float amp, int rate) {
  std::vector<float> v(static_cast<size_t>(frames));
  for (int64_t i = 0; i < frames; ++i) {
    v[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2 * kPi * hz * i / rate));
  }
  return v;
}

CompiledPtr Compile(const MixPlan& plan) {
  SourceStore store(plan.sampleRate, 2, "/tmp");
  auto r = PrepareMix(plan, &store, nullptr);
  EXPECT_TRUE(r.ok()) << r.status.errorCode << " " << r.status.errorMessage;
  return r.value;
}

std::vector<float> RenderAll(const CompiledMix& m) {
  std::vector<float> out(static_cast<size_t>(m.frames * m.channels));
  RenderMix(m, 0, static_cast<int>(m.frames), out.data());
  return out;
}

/** Positive-going zero crossings of channel `c` in `[from, to)`. */
int Crossings(const std::vector<float>& v, int channels, int c, int64_t from, int64_t to) {
  int n = 0;
  for (int64_t i = from + 1; i < to; ++i) {
    if (v[static_cast<size_t>((i - 1) * channels + c)] < 0 &&
        v[static_cast<size_t>(i * channels + c)] >= 0) {
      ++n;
    }
  }
  return n;
}

double Rms(const std::vector<float>& v, int channels, int c, int64_t from, int64_t to) {
  double s = 0;
  for (int64_t i = from; i < to; ++i) {
    const double x = v[static_cast<size_t>(i * channels + c)];
    s += x * x;
  }
  return std::sqrt(s / static_cast<double>(to - from));
}

/**
 * A finished live buffer of `src` whose spool kept only its last second: it
 * dropped its first frames and its first audio.
 */
std::shared_ptr<LiveVideoEntry> CappedLive(const std::string& src) {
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

std::vector<float> ReadF32(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  const auto bytes = static_cast<size_t>(in.tellg());
  std::vector<float> v(bytes / sizeof(float));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(bytes));
  return v;
}

}  // namespace

TEST(AudioMixFfmpeg, MixedSampleRatesAreResampledBandLimited) {
  ASSERT_TRUE(pa_resampler_is_band_limited());
  const std::string a = Buffer(Sine(44100, 1000.0, 0.5f, 44100), 44100);
  const std::string b = Buffer(Sine(16000, 500.0, 0.5f, 16000), 16000);
  MixPlan p;
  p.channels = 2;
  Clip ca;
  ca.id = "a";
  ca.source.ref = a;
  ca.pan = -1;  // left only
  Clip cb;
  cb.id = "b";
  cb.source.ref = b;
  cb.pan = 1;  // right only
  p.clips = {ca, cb};
  auto m = Compile(p);
  ASSERT_EQ(m->frames, 48000) << "1 s at 48 kHz from both";
  EXPECT_EQ(m->clips[0].source->frames, 48000);
  EXPECT_EQ(m->clips[1].source->frames, 48000);
  const auto out = RenderAll(*m);
  // Frequencies kept: 1 kHz left, 500 Hz right (over the middle 0.8 s).
  EXPECT_NEAR(Crossings(out, 2, 0, 4800, 43200), 800, 1);
  EXPECT_NEAR(Crossings(out, 2, 1, 4800, 43200), 400, 1);
  // Level kept within 0.05 dB (0.5 peak → RMS 0.3536).
  const double want = 0.5 / std::sqrt(2.0);
  EXPECT_NEAR(20 * std::log10(Rms(out, 2, 0, 4800, 43200) / want), 0.0, 0.05);
  EXPECT_NEAR(20 * std::log10(Rms(out, 2, 1, 4800, 43200) / want), 0.0, 0.05);
  size_t ram = 0, mapped = 0;
  SourceStore store(48000, 2, "/tmp");
  SourceNeed need;
  need.ref = ca.source;
  auto src = store.Acquire(need, nullptr);
  ASSERT_TRUE(src.ok());
  store.Memory(&ram, &mapped);
  EXPECT_EQ(ram, 48000 * sizeof(float)) << "a resampled source is held in RAM";
  pa_release_buffer(a);
  pa_release_buffer(b);
}

// A resampled buffer above the RAM limit is written to its spool file while it
// is resampled (no copy of it in memory), and holds the same samples as the
// whole-buffer resampler gives.
TEST(AudioMixFfmpeg, ALongResampledBufferIsStreamedIntoTheSpool) {
  const int64_t inFrames = 16000 * 46;  // 46 s -> 2208000 frames at 48 kHz: 8.4 MiB
  const auto in = Sine(inFrames, 440, 0.4f, 16000);
  const std::string id = Buffer(in, 16000);
  SourceStore store(48000, 2, ::testing::TempDir());
  SourceNeed need;
  need.ref.kind = SourceKind::Buffer;
  need.ref.ref = id;
  auto got = store.Acquire(need, nullptr);
  ASSERT_TRUE(got.ok()) << got.status.errorMessage;
  size_t ram = 0;
  size_t mapped = 0;
  store.Memory(&ram, &mapped);
  EXPECT_EQ(ram, 0u);
  EXPECT_EQ(mapped, 2208000u * sizeof(float));
  std::vector<float> ref;
  std::string err;
  ASSERT_TRUE(pa_resample_mono(in.data(), in.size(), 16000, 48000, &ref, &err)) << err;
  ASSERT_EQ(got.value->frames, static_cast<int64_t>(ref.size()));
  EXPECT_EQ(std::memcmp(got.value->data, ref.data(), ref.size() * sizeof(float)), 0);
}

TEST(AudioMixFfmpeg, HighFrequenciesDoNotFoldBackWhenDownsampling) {
  // 20 kHz at 48 kHz mixed at 16 kHz: above the new Nyquist, so it is filtered
  // out instead of aliasing to 4 kHz.
  const std::string a = Buffer(Sine(48000, 20000.0, 0.5f, 48000), 48000);
  MixPlan p;
  p.sampleRate = 16000;
  p.channels = 1;
  Clip c;
  c.id = "hf";
  c.source.ref = a;
  p.clips = {c};
  const auto out = RenderAll(*Compile(p));
  EXPECT_LT(Rms(out, 1, 0, 1600, 14400), 0.005) << "suppressed by > 37 dB";
  pa_release_buffer(a);
}

TEST(AudioMixFfmpeg, VideoTrackStaysStereoAndMatchesTheExtractor) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  ASSERT_EQ(e->audioTrack()->channels, 2);
  MixPlan p;
  Clip c;
  c.id = "track";
  c.source.kind = SourceKind::Video;
  c.source.ref = e->id();
  c.sourceInUs = 1'000'000;
  c.sourceOutUs = 2'000'000;
  c.startUs = 500'000;
  p.clips = {c};
  auto m = Compile(p);
  ASSERT_EQ(m->clips[0].source->channels, 2);
  ASSERT_EQ(m->frames, 72000);
  const auto out = RenderAll(*m);

  const std::string path = std::string("/tmp/mix_ref_") + UuidV4() + ".f32";
  AudioExtractOptions o;
  o.rangeStartUs = 1'000'000;
  o.rangeEndUs = 2'000'000;
  o.targetSampleRate = 48000;
  o.channels = 2;
  AudioExtractResult res;
  ASSERT_TRUE(VideoAudioExtractor::Run(e, o, path, nullptr, nullptr, &res).ok);
  EXPECT_EQ(res.channels, 2);
  const auto ref = ReadF32(path);
  std::remove(path.c_str());
  ASSERT_GE(ref.size(), 48000u * 2);
  for (int64_t f = 0; f < 24000; ++f) {
    ASSERT_EQ(out[static_cast<size_t>(f * 2)], 0.f);
  }
  for (int64_t f = 0; f < 48000; ++f) {
    ASSERT_EQ(out[static_cast<size_t>((24000 + f) * 2)], ref[static_cast<size_t>(f * 2)]) << f;
    ASSERT_EQ(out[static_cast<size_t>((24000 + f) * 2 + 1)],
              ref[static_cast<size_t>(f * 2 + 1)])
        << f;
  }
  VideoRegistry::Instance().Release(e->id());
}

// A video source's extraction that fails because its decoder died must fail the
// mix with the decoder's code; only a range without samples is silence.
TEST(AudioMixFfmpeg, OnlyAnEmptyRangeOfAVideoSourceIsSilence) {
  AudioExtractResult empty;
  empty.noSamplesInRange = true;
  const Status noSamples = Status::Fail(kErrAudioDecodeFailed, "no samples in range");
  EXPECT_TRUE(IsSilenceNotFailure(noSamples, empty));
  EXPECT_TRUE(IsSilenceNotFailure(Status::Fail(kErrInvalidArgument, "empty extract range"),
                                  AudioExtractResult{}));
  // The same code without the flag is a real decode failure.
  const Status dead = Status::Fail(kErrAudioDecodeFailed, "extract swr_convert");
  EXPECT_FALSE(IsSilenceNotFailure(dead, AudioExtractResult{}));
  EXPECT_FALSE(IsSilenceNotFailure(Status::Fail(kErrSpoolIo, "open extract f32"),
                                   AudioExtractResult{}));
  EXPECT_FALSE(IsSilenceNotFailure(Status::Ok(), AudioExtractResult{}));
}

// The extractor flags the empty range, so a range past the decoded audio is
// told from a decode failure.
TEST(AudioMixFfmpeg, TheExtractorFlagsAnEmptyRange) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto e = opened.value;
  AudioExtractOptions o;
  o.rangeStartUs = 0;
  o.rangeEndUs = 1000;  // under the first real sample (priming) or a fraction of a frame
  o.targetSampleRate = 48000;
  o.channels = 2;
  AudioExtractResult res;
  const std::string path = std::string("/tmp/mix_empty_") + UuidV4() + ".f32";
  const Status st = VideoAudioExtractor::Run(e, o, path, nullptr, nullptr, &res);
  std::remove(path.c_str());
  if (!st.ok) {
    EXPECT_TRUE(IsSilenceNotFailure(st, res)) << st.errorCode << " " << st.errorMessage;
  }
  VideoRegistry::Instance().Release(e->id());
}

TEST(AudioMixFfmpeg, StretchedVideoTrackClipStaysOnTheTimeline) {
  // A video range does not start at 0 (its source time axis has an origin):
  // the stretched clip must still cover (out - in) / speed from its start, and
  // with keepPitch false it is the plain resampled reference, sample for
  // sample in step (lag 0).
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto e = opened.value;
  MixPlan base;
  base.channels = 2;
  Clip c;
  c.id = "track";
  c.source.kind = SourceKind::Video;
  c.source.ref = e->id();
  c.sourceInUs = 1'000'000;
  c.sourceOutUs = 3'000'000;
  c.startUs = 500'000;
  base.clips = {c};
  auto ref = Compile(base);  // speed 1: 2 s from 0.5 s
  const auto refOut = RenderAll(*ref);
  for (bool keepPitch : {true, false}) {
    MixPlan p = base;
    p.clips[0].speed = 2.0;
    p.clips[0].keepPitch = keepPitch;
    auto m = Compile(p);
    ASSERT_TRUE(m);
    EXPECT_EQ(m->frames, 24000 + 48000) << "1 s at 2x from 0.5 s";
    EXPECT_EQ(m->clips[0].end - m->clips[0].start, 48000);
    const auto out = RenderAll(*m);
    // The reference read at 2x: frame t of the clip is the reference at 2t.
    // Compare the envelopes (RMS per 20 ms) which the stretch must follow.
    double num = 0;
    double da = 0;
    double db = 0;
    for (int64_t k = 5; k < 45; ++k) {
      const int64_t f0 = 24000 + k * 960;
      double a = 0;
      double b = 0;
      for (int64_t i = 0; i < 960; ++i) {
        const double x = out[static_cast<size_t>((f0 + i) * 2)];
        a += x * x;
        const double y = refOut[static_cast<size_t>((24000 + (k * 960 + i) * 2) * 2)];
        b += y * y;
      }
      num += std::sqrt(a) * std::sqrt(b);
      da += a;
      db += b;
    }
    const double corr = num / std::sqrt(da * db);
    EXPECT_GT(corr, 0.9) << (keepPitch ? "stretch" : "resample");
  }
  VideoRegistry::Instance().Release(e->id());
}

TEST(AudioMixFfmpeg, TrackMixEqualsThePieceByPieceExtraction) {
  // The export's track sound used to be one extraction per piece laid back to
  // back (ConcatPcmSource): `lead` frames of silence, the piece's samples, and
  // silence up to the piece's length. The mix must give the same samples.
  for (const char* name : {"av_clicks_aac.mp4", "av_audio_late.mp4", "av_h264_aac.mp4"}) {
    if (!Exists(Fixture(name))) GTEST_SKIP() << "fixture missing " << name;
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(name));
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    auto e = opened.value;
    const int rate = e->audioTrack()->sampleRate;
    ExportPlan plan;
    // Ranges that overlap, nest ([200, 600) ms inside [100, 700) ms) and repeat.
    ASSERT_TRUE(BuildExportPlan({{900'000, 1'433'333, 0}, ExportRange::Blank(250'000),
                                 {100'000, 700'000, 0}, {0, 366'666, 0},
                                 {200'000, 600'000, 0}, {100'000, 700'000, 0}},
                                e->timeline()->startUs(), e->timeline()->endUs(), &plan)
                    .ok);
    // Reference: the old algorithm, mono.
    std::vector<float> ref;
    for (const ExportPiece& piece : plan.pieces) {
      const int64_t length =
          FramesAt(piece.outEndUs(), rate) - FramesAt(piece.outStartUs, rate);
      std::vector<float> part(static_cast<size_t>(length), 0.f);
      if (!piece.blank) {
        const std::string path = std::string("/tmp/mix_old_") + UuidV4() + ".f32";
        AudioExtractOptions o;
        o.rangeStartUs = piece.srcFromUs;
        o.rangeEndUs = piece.srcToUs;
        o.targetSampleRate = rate;
        AudioExtractResult res;
        if (VideoAudioExtractor::Run(e, o, path, nullptr, nullptr, &res).ok) {
          const auto got = ReadF32(path);
          const int64_t lead =
              std::max<int64_t>(0, FramesAt(res.mediaStartUs - piece.srcFromUs, rate));
          for (int64_t i = 0; i < res.numSamples && lead + i < length; ++i) {
            part[static_cast<size_t>(lead + i)] = got[static_cast<size_t>(i)];
          }
        }
        std::remove(path.c_str());
      }
      ref.insert(ref.end(), part.begin(), part.end());
    }
    SourceStore store(rate, 1, "/tmp");
    store.SetExactVideoRanges(true);  // as the export does
    auto prepared = PrepareMix(TrackMixPlan(plan, e->id(), rate, 1), &store, nullptr);
    ASSERT_TRUE(prepared.ok()) << prepared.status.errorMessage;
    auto m = prepared.value;
    ASSERT_EQ(m->frames, static_cast<int64_t>(ref.size())) << name;
    const auto out = RenderAll(*m);
    int64_t diff = 0;
    for (size_t i = 0; i < ref.size(); ++i) {
      if (out[i] != ref[i]) ++diff;
    }
    EXPECT_EQ(diff, 0) << name << ": samples that differ from the old export sound";
    VideoRegistry::Instance().Release(e->id());
  }
}

TEST(AudioMixFfmpeg, RenderToBufferGivesAnInterleavedStereoAudioBuffer) {
  const std::string a = Buffer(Sine(4800, 440.0, 0.5f, 48000), 48000);
  MixPlan p;
  Clip c;
  c.id = "a";
  c.source.ref = a;
  p.clips = {c};
  auto m = Compile(p);
  auto rendered = RenderMixToBuffer(*m, 480, 4800, "/tmp", nullptr);
  ASSERT_TRUE(rendered.ok()) << rendered.status.errorMessage;
  PaOfflineSampleView view;
  std::string code, msg;
  ASSERT_TRUE(pa_acquire_offline_sample_view(rendered.value, -1, -1, &view, &code, &msg));
  EXPECT_EQ(view.entry->channelCount, 2);
  EXPECT_EQ(view.sampleRate, 48000);
  ASSERT_EQ(view.count, (4800u - 480u) * 2u);
  EXPECT_EQ(view.entry->durationUs(), int64_t{4800 - 480} * 1000000 / 48000)
      << "a stereo buffer's duration counts frames, not samples";
  const auto all = RenderAll(*m);
  EXPECT_EQ(view.data[0], all[480 * 2]);
  EXPECT_EQ(view.data[1], all[480 * 2 + 1]);
  pa_release_buffer(rendered.value);
  pa_release_buffer(a);
}

namespace {

/** A 16-bit PCM WAV: interleaved `samples` (−1..1), `channels` per frame. */
std::string WriteWav(const std::vector<float>& samples, int rate, int channels) {
  const std::string path = std::string("/tmp/mix_src_") + UuidV4() + ".wav";
  FILE* f = std::fopen(path.c_str(), "wb");
  const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * 2);
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fwrite("RIFF", 1, 4, f);
  u32(36 + dataBytes);
  std::fwrite("WAVEfmt ", 1, 8, f);
  u32(16);
  u16(1);
  u16(static_cast<uint16_t>(channels));
  u32(static_cast<uint32_t>(rate));
  u32(static_cast<uint32_t>(rate * channels * 2));
  u16(static_cast<uint16_t>(channels * 2));
  u16(16);
  std::fwrite("data", 1, 4, f);
  u32(dataBytes);
  for (float s : samples) {
    const int16_t v = static_cast<int16_t>(std::lround(std::clamp(s, -1.f, 1.f) * 32767.f));
    std::fwrite(&v, 2, 1, f);
  }
  std::fclose(f);
  return path;
}

}  // namespace

TEST(AudioMixFfmpeg, FileSourcesAreDecodedStereoAtTheMixRate) {
  InstallMixFileDecoder();
  std::vector<float> lr;
  for (int i = 0; i < 44100; ++i) {
    lr.push_back(0.5f * static_cast<float>(std::sin(2 * kPi * 441.0 * i / 44100)));
    lr.push_back(0.25f * static_cast<float>(std::sin(2 * kPi * 882.0 * i / 44100)));
  }
  const std::string wav = WriteWav(lr, 44100, 2);
  MixPlan p;
  Clip c;
  c.id = "music";
  c.source.kind = SourceKind::File;
  c.source.ref = wav;
  c.sourceInUs = 100'000;
  c.sourceOutUs = 900'000;
  p.clips = {c};
  auto m = Compile(p);
  ASSERT_TRUE(m);
  EXPECT_EQ(m->clips[0].source->channels, 2);
  EXPECT_NEAR(static_cast<double>(m->clips[0].source->frames), 48000.0, 2.0);
  EXPECT_EQ(m->frames, 38400);
  const auto out = RenderAll(*m);
  EXPECT_NEAR(Crossings(out, 2, 0, 0, 38400), 353, 1) << "441 Hz left";
  EXPECT_NEAR(Crossings(out, 2, 1, 0, 38400), 706, 1) << "882 Hz right";
  EXPECT_NEAR(Rms(out, 2, 0, 0, 38400), 0.5 / std::sqrt(2.0), 0.005);
  EXPECT_NEAR(Rms(out, 2, 1, 0, 38400), 0.25 / std::sqrt(2.0), 0.005);

  // The identity keys the decoded file: the same file at a new path (a fresh
  // temp copy) is reused, a different file behind the same path is not.
  {
    SourceStore store(48000, 2, "/tmp");
    SourceNeed a;
    a.ref.kind = SourceKind::File;
    a.ref.ref = "file:one\n" + wav;
    auto first = store.Acquire(a, nullptr);
    ASSERT_TRUE(first.ok()) << first.status.errorMessage;
    const std::string copy = wav + ".copy.wav";
    {
      std::ifstream in(wav, std::ios::binary);
      std::ofstream out(copy, std::ios::binary);
      out << in.rdbuf();
    }
    SourceNeed again = a;
    again.ref.ref = "file:one\n" + copy;
    auto second = store.Acquire(again, nullptr);
    ASSERT_TRUE(second.ok());
    EXPECT_EQ(second.value.get(), first.value.get()) << "same identity: decoded once";
    std::vector<float> mono(48000, 0.1f);
    const std::string other = WriteWav(mono, 48000, 1);
    std::rename(other.c_str(), copy.c_str());  // another file behind the same path
    SourceNeed different;
    different.ref.kind = SourceKind::File;
    different.ref.ref = "file:two\n" + copy;
    auto third = store.Acquire(different, nullptr);
    ASSERT_TRUE(third.ok());
    EXPECT_NE(third.value.get(), first.value.get());
    EXPECT_EQ(third.value->channels, 1);
    std::remove(copy.c_str());
  }
  std::remove(wav.c_str());

  // A missing file is a clear error.
  Clip bad = c;
  bad.source.ref = "/tmp/no_such_file.wav";
  p.clips = {bad};
  SourceStore store(48000, 2, "/tmp");
  auto r = PrepareMix(p, &store, nullptr);
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(r.status.errorCode, kErrMixSourceFailed);
}

namespace {

/** Counts the blocks a preview asks it for. */
class CountingProvider : public preview::IPcmProvider {
 public:
  int sampleRate() const override { return 48000; }
  int channels() const override { return 2; }
  void Seek(int64_t tUs) override { pos_ = tUs * 48000 / 1000000; }
  int Render(float* out, int frames, int64_t* ptsUs) override {
    ++renders;
    std::fill(out, out + frames * 2, 0.f);
    if (ptsUs) *ptsUs = pos_ * 1000000 / 48000;
    pos_ += frames;
    return frames;
  }
  std::atomic<int> renders{0};

 private:
  int64_t pos_ = 0;
};

/** An audio output that takes everything. */
class SinkAudio : public preview::IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override {}
  void Pause() override {}
  void Flush(uint64_t) override {}
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override { return frames; }
  void Close() override {}
};

}  // namespace

namespace {

/** A mix that has `frames` frames of sound and then ends. */
class FiniteProvider : public preview::IPcmProvider {
 public:
  explicit FiniteProvider(int64_t frames) : total_(frames) {}
  int sampleRate() const override { return 48000; }
  int channels() const override { return 2; }
  void Seek(int64_t tUs) override { pos_ = std::min(total_, tUs * 48000 / 1000000); }
  int Render(float* out, int frames, int64_t* ptsUs) override {
    const int n = static_cast<int>(std::min<int64_t>(frames, total_ - pos_));
    if (n <= 0) return 0;
    std::fill(out, out + n * 2, 0.f);
    if (ptsUs) *ptsUs = pos_ * 1000000 / 48000;
    pos_ += n;
    return n;
  }

 private:
  int64_t total_;
  int64_t pos_ = 0;
};

/** A picture output that shows its first frame on the first Drain after each flush. */
class FirstFrameOnDrain : public preview::IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override { return Status::Ok(); }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t gen) override {
    gen_ = gen;
    shown_ = false;
  }
  void SignalEos(uint64_t) override {}
  void Drain(int64_t, int64_t, int64_t) override {
    if (!shown_ && gen_ != 0 && onFirstFrameShown) {
      shown_ = true;
      onFirstFrameShown(gen_, 0);
    }
  }
  preview::VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  uint64_t gen_ = 0;
  bool shown_ = false;
};

/** An output that notes its starts, flushes and the end of its stream. */
class EndNotingAudio : public preview::IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override { ++starts; }
  void Pause() override {}
  void EndOfStream() override { ++ends; }
  void Flush(uint64_t) override {
    ++flushes;
    written = 0;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int64_t FramesWritten() override { return written; }
  int Write(const float*, int frames, int64_t) override {
    written += frames;
    return frames;
  }
  void Close() override {}
  std::atomic<int> starts{0};
  std::atomic<int> ends{0};
  std::atomic<int> flushes{0};
  int64_t written = 0;
};

}  // namespace

// The sound of a mix ends once, the output is told once; a new mix (or the same one
// after a seek) restarts the sound: the output is started again and its stream ends
// again at the new end.
TEST(AudioMixPreview, TheStreamEndsOncePerRunAndANewMixRestartsTheSound) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  preview::PreviewPlayerOptions opts;
  opts.audioDecision = preview::AudioDecision::Track;
  auto player = std::make_shared<preview::PreviewPlayer>("vprev_mix_end_test", entry, opts);
  ASSERT_TRUE(player->Post({preview::PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({preview::PreviewInputKind::Prepared}, 0).status.ok);
  auto out = std::make_unique<EndNotingAudio>();
  EndNotingAudio* o = out.get();
  player->TakeAudioRenderer(std::move(out));
  player->TakeVideoRenderer(std::make_unique<FirstFrameOnDrain>());
  player->Post({preview::PreviewInputKind::SurfaceAttached}, 0);
  for (int i = 0; i < 5; ++i) player->PumpOnce();

  ASSERT_TRUE(player->SetAudioProvider(std::make_shared<FiniteProvider>(48000 / 5)).ok);
  player->Post({preview::PreviewInputKind::Play}, player->state().positionUs);
  for (int i = 0; i < 60 && o->ends.load() == 0; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 1) << "the stream ends when its last frame is written";
  EXPECT_GT(o->written, 0);
  const int startsAtEnd = o->starts.load();
  for (int i = 0; i < 40; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 1) << "once per run";

  // A longer mix replaces it: the feeds restart, the output starts again and ends again.
  ASSERT_TRUE(player->SetAudioProvider(std::make_shared<FiniteProvider>(48000)).ok);
  for (int i = 0; i < 600 && o->ends.load() < 2; ++i) player->PumpOnce();
  EXPECT_GT(o->starts.load(), startsAtEnd) << "the output plays again after the new mix";
  EXPECT_EQ(o->ends.load(), 2);
  EXPECT_GT(o->written, 48000 / 5) << "the new mix wrote its sound";

  player->Post({preview::PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

TEST(AudioMixPreview, DetachingTheMixStopsItsRenderingAtOnce) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  preview::PreviewPlayerOptions opts;
  opts.audioDecision = preview::AudioDecision::Track;
  auto player = std::make_shared<preview::PreviewPlayer>("vprev_mix_test", entry, opts);
  ASSERT_TRUE(player->Post({preview::PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(player->Post({preview::PreviewInputKind::Prepared}, 0).status.ok);
  player->TakeAudioRenderer(std::make_unique<SinkAudio>());

  for (const bool playing : {true, false}) {
    auto mix = std::make_shared<CountingProvider>();
    ASSERT_TRUE(player->SetAudioProvider(mix).ok);
    player->Post({preview::PreviewInputKind::Play}, player->state().positionUs);
    for (int i = 0; i < 20; ++i) player->PumpOnce();
    EXPECT_GT(mix->renders.load(), 0) << "the preview plays the mix";
    if (!playing) {
      player->Post({preview::PreviewInputKind::Pause}, player->state().positionUs);
      for (int i = 0; i < 5; ++i) player->PumpOnce();
    }
    ASSERT_TRUE(player->SetAudioProvider(nullptr).ok);
    const int after = mix->renders.load();
    for (int i = 0; i < 20; ++i) player->PumpOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_EQ(mix->renders.load(), after)
        << (playing ? "playing" : "paused") << ": rendered after detach";
    EXPECT_FALSE(player->hasAudioProvider());
  }
  player->Post({preview::PreviewInputKind::Release}, 0);
  player.reset();
  VideoRegistry::Instance().Release(entry->id());
}

// One playhead per mixer: attaching a mixer to a second preview takes it from
// the first (two previews would render one MixEngine from two feeder threads).
TEST(AudioMixPreview, AttachingAMixerToASecondPreviewDetachesItFromTheFirst) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  pa_configure_cache_dir(::testing::TempDir());
  std::vector<float> samples(48000, 0.25f);
  std::string json, code, msg;
  ASSERT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), 48000, 1, &json,
                                             &code, &msg))
      << msg;
  const auto at = json.find("off_");
  const std::string buf = json.substr(at, json.find('"', at) - at);
  MixPlan plan;
  Clip c;
  c.id = "a";
  c.source.ref = buf;
  c.sourceOutUs = 1'000'000;
  plan.clips = {c};
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(plan, &nums, &strs);
  const std::string created = bridge::Create(nums, strs, "");
  ASSERT_EQ(created.find("errorCode"), std::string::npos) << created;
  const auto mat = created.find("mix_");
  const std::string mid = created.substr(mat, created.find('"', mat) - mat);

  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  auto& previews = preview::PreviewRegistry::Instance();
  preview::PreviewPlayerOptions opts;
  opts.audioDecision = preview::AudioDecision::Track;
  auto a = previews.Create(entry, opts);
  auto b = previews.Create(entry, opts);
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  for (auto* p : {a.get(), b.get()}) {
    ASSERT_TRUE(p->Post({preview::PreviewInputKind::Prepare}, 0).status.ok);
    ASSERT_TRUE(p->Post({preview::PreviewInputKind::Prepared}, 0).status.ok);
    p->TakeAudioRenderer(std::make_unique<SinkAudio>());
  }

  const std::string first = bridge::AttachPreview(mid, a->id());
  ASSERT_EQ(first.find("errorCode"), std::string::npos) << first;
  ASSERT_NE(bridge::MixerOfProvider(a->audioProvider()), nullptr);
  const std::string second = bridge::AttachPreview(mid, b->id());
  ASSERT_EQ(second.find("errorCode"), std::string::npos) << second;
  EXPECT_NE(bridge::MixerOfProvider(b->audioProvider()), nullptr);
  EXPECT_EQ(bridge::MixerOfProvider(a->audioProvider()), nullptr)
      << "the first preview still renders the mixer";
  // Attaching again to the preview that plays it keeps it there.
  ASSERT_EQ(bridge::AttachPreview(mid, b->id()).find("errorCode"), std::string::npos);
  EXPECT_NE(bridge::MixerOfProvider(b->audioProvider()), nullptr);

  bridge::Release(mid);
  EXPECT_EQ(bridge::MixerOfProvider(b->audioProvider()), nullptr);
  previews.Release(a->id());
  previews.Release(b->id());
  VideoRegistry::Instance().Release(entry->id());
  pa_release_buffer(buf);
}

// A finished live buffer that dropped its first audio holds it from its oldest
// packet on (HeldAudioStartUs), not from the first real sample of its timeline:
// a clip over audio it dropped is silence (as a range the track has no sound
// in), not a failed mix, and a clip over the held audio places it at its time.
TEST(AudioMixFfmpeg, ACappedLiveBufferHoldsItsSoundFromItsOldestAudio) {
  if (!Exists(Fixture("av_clicks_aac.mp4"))) GTEST_SKIP() << "fixture missing";
  auto live = CappedLive(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(live);
  const int64_t held = HeldAudioStartUs(*live);
  const int64_t firstReal = FirstRealAudioSampleUs(*live->audioTrack(),
                                                   live->audioTimeline()->startUs());
  ASSERT_GT(held, firstReal + 1000000) << "the spool dropped the first audio";
  MixPlan p;
  Clip c;
  c.id = "dropped";
  c.source.kind = SourceKind::Video;
  c.source.ref = live->id();
  // Audio the buffer no longer holds, from the timeline's first real sample on.
  c.sourceInUs = firstReal + 100000;
  c.sourceOutUs = firstReal + 600000;
  c.startUs = 0;
  p.clips = {c};
  SourceStore store(p.sampleRate, 2, "/tmp");
  auto r = PrepareMix(p, &store, nullptr);
  ASSERT_TRUE(r.ok()) << r.status.errorCode << " " << r.status.errorMessage;
  const auto out = RenderAll(*r.value);
  ASSERT_FALSE(out.empty());
  EXPECT_EQ(*std::max_element(out.begin(), out.end()), 0.f);
  EXPECT_EQ(*std::min_element(out.begin(), out.end()), 0.f);
  VideoRegistry::Instance().Release(live->id());
}
