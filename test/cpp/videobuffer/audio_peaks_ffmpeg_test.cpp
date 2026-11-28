// Audio peaks (E11) with FFmpeg: files and video tracks against references
// computed outside the SDK (scripts/peaks/reference_peaks.py: ffmpeg decodes,
// the buckets are assigned with a different formula), and the memory bound
// with a long file.

#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "peaks/PeaksCompute.h"
#include "peaks/PeaksFile.h"
#include "peaks/PeaksStore.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::peaks;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool Exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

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

struct Golden {
  int rate = 0;
  int srcChannels = 0;
  int64_t bucketUs = 0;
  int channels = 0;
  int64_t count = 0;
  int64_t frames = 0;
  std::vector<float> data;
};

Golden LoadGolden(const char* name) {
  Golden g;
  std::ifstream in(Fixture((std::string("expected/") + name).c_str()));
  EXPECT_TRUE(in.good()) << name;
  in >> g.rate >> g.srcChannels >> g.bucketUs >> g.channels >> g.count >> g.frames;
  for (int64_t i = 0; i < g.count * g.channels * 2; ++i) {
    float v = 0;
    in >> v;
    g.data.push_back(v);
  }
  return g;
}

PeaksRequest FileRequest(const char* fixture, int64_t bucketUs, int channels) {
  InstallPeaksFileDecoder();
  PeaksRequest r;
  r.kind = PeaksSourceKind::File;
  r.ref = Fixture(fixture);
  r.bucketUs = bucketUs;
  r.channels = channels;
  return r;
}

/** Compares exactly (lossless sources) or within `tol`. */
void ExpectPeaks(const PeaksData& d, const Golden& g, float tol, const char* what) {
  ASSERT_EQ(d.sampleRate, g.rate) << what;
  ASSERT_EQ(d.bucketCount(), g.count) << what;
  ASSERT_EQ(d.channels, g.channels) << what;
  ASSERT_EQ(d.data.size(), g.data.size()) << what;
  EXPECT_EQ(d.frames, g.frames) << what;
  float worst = 0;
  for (size_t i = 0; i < g.data.size(); ++i) {
    worst = std::max(worst, std::fabs(d.data[i] - g.data[i]));
    if (tol == 0.f) {
      ASSERT_EQ(d.data[i], g.data[i]) << what << " at " << i;
    }
  }
  EXPECT_LE(worst, tol) << what;
}

void WriteWavMono16(const std::string& path, int rate, int64_t frames,
                    int64_t* peakAbs = nullptr) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  ASSERT_NE(f, nullptr);
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  const uint32_t dataBytes = static_cast<uint32_t>(frames * 2);
  std::fwrite("RIFF", 1, 4, f);
  u32(36 + dataBytes);
  std::fwrite("WAVEfmt ", 1, 8, f);
  u32(16);
  u16(1);
  u16(1);
  u32(static_cast<uint32_t>(rate));
  u32(static_cast<uint32_t>(rate * 2));
  u16(2);
  u16(16);
  std::fwrite("data", 1, 4, f);
  u32(dataBytes);
  std::vector<int16_t> block(1 << 16);
  int64_t done = 0;
  int64_t peak = 0;
  while (done < frames) {
    const int64_t n = std::min<int64_t>(static_cast<int64_t>(block.size()), frames - done);
    for (int64_t i = 0; i < n; ++i) {
      // A slow ramp per second with a spike at the start of each minute.
      const int64_t t = done + i;
      int16_t v = static_cast<int16_t>((t % rate) * 20000 / rate - 10000);
      if (t % (int64_t{rate} * 60) == 5) v = 32000;
      block[static_cast<size_t>(i)] = v;
      peak = std::max<int64_t>(peak, std::abs(v));
    }
    std::fwrite(block.data(), 2, static_cast<size_t>(n), f);
    done += n;
  }
  std::fclose(f);
  if (peakAbs) *peakAbs = peak;
}

/** Current resident set in bytes (0 where unknown). */
size_t ResidentBytes() {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                &n) != KERN_SUCCESS) {
    return 0;
  }
  return info.resident_size;
#else
  std::ifstream in("/proc/self/statm");
  size_t total = 0, resident = 0;
  in >> total >> resident;
  return resident * static_cast<size_t>(sysconf(_SC_PAGESIZE));
#endif
}

}  // namespace

TEST(AudioPeaksFile, LosslessFileMatchesTheExternalReferenceExactly) {
  if (!Exists(Fixture("peaks_ref_stereo.flac"))) GTEST_SKIP();
  struct Case { const char* golden; int64_t bucketUs; int channels; };
  const Case cases[] = {
      {"peaks_flac_50000_c1.txt", 50000, 1},  // stereo averaged
      {"peaks_flac_50000_c2.txt", 50000, 2},  // left / right
      {"peaks_flac_7777_c2.txt", 7777, 2},    // 171.5 frames per bucket
  };
  for (const Case& c : cases) {
    PeaksStats stats;
    auto res = ComputePeaks(FileRequest("peaks_ref_stereo.flac", c.bucketUs, c.channels), nullptr,
                            &stats);
    ASSERT_TRUE(res.ok()) << res.status.errorMessage;
    ExpectPeaks(*res.value, LoadGolden(c.golden), 0.f, c.golden);
    EXPECT_EQ(res.value->bucketUs, c.bucketUs);
    EXPECT_LE(stats.workingBytes, res.value->byteLength() * 2 + 1024) << "no PCM is kept";
  }
}

TEST(AudioPeaksFile, ARangeCountsFromItsStart) {
  if (!Exists(Fixture("peaks_ref_stereo.flac"))) GTEST_SKIP();
  PeaksRequest r = FileRequest("peaks_ref_stereo.flac", 20000, 1);
  r.fromUs = 300000;
  r.toUs = 1200000;
  auto res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  ExpectPeaks(*res.value, LoadGolden("peaks_flac_20000_c1_range.txt"), 0.f, "range");
  EXPECT_EQ(res.value->startUs, 300000);
}

TEST(AudioPeaksFile, BucketsModeFitsTheCountAndStaysExact) {
  if (!Exists(Fixture("peaks_ref_stereo.flac"))) GTEST_SKIP();
  PeaksRequest r = FileRequest("peaks_ref_stereo.flac", 0, 1);
  r.buckets = 40;
  auto res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  // 2.0 s over 40 buckets: 50 ms, the same as the reference's 50 ms golden.
  EXPECT_EQ(res.value->bucketCount(), 40);
  EXPECT_EQ(res.value->bucketUs, 50000);
  ExpectPeaks(*res.value, LoadGolden("peaks_flac_50000_c1.txt"), 0.f, "buckets 40");
  // A file without a trustworthy length still ends within the count.
  r.buckets = 7;
  res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok());
  EXPECT_LE(res.value->bucketCount(), 7);
  EXPECT_GE(res.value->bucketCount(), 4);
}

TEST(AudioPeaksFile, LossyFileMatchesTheReferenceWithinTheDecodersDifference) {
  if (!Exists(Fixture("peaks_ref_lossy.mp3"))) GTEST_SKIP();
  auto res = ComputePeaks(FileRequest("peaks_ref_lossy.mp3", 100000, 1), nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  // The SDK decoder and the ffmpeg CLI differ in the priming samples they
  // drop, so the buckets are compared, not the samples.
  const Golden g = LoadGolden("peaks_mp3_100000_c1.txt");
  ASSERT_EQ(res.value->bucketCount(), g.count);
  float worst = 0;
  for (size_t i = 0; i < g.data.size(); ++i) {
    worst = std::max(worst, std::fabs(res.value->data[i] - g.data[i]));
  }
  EXPECT_LT(worst, 0.01f) << "peaks are about 0.1 in this clip";
  EXPECT_NEAR(static_cast<double>(res.value->frames), static_cast<double>(g.frames), 2304.0);
}

TEST(AudioPeaksFile, ErrorsAndCancel) {
  InstallPeaksFileDecoder();
  PeaksRequest r;
  r.kind = PeaksSourceKind::File;
  r.ref = "/nonexistent/none.wav";
  r.bucketUs = 100000;
  auto res = ComputePeaks(r, nullptr, nullptr);
  EXPECT_FALSE(res.ok());
  EXPECT_EQ(res.status.errorCode, std::string(kErrPeaksSource));
  if (!Exists(Fixture("peaks_ref_stereo.flac"))) return;
  PeaksRequest c = FileRequest("peaks_ref_stereo.flac", 50000, 1);
  std::atomic<bool> cancel{true};
  EXPECT_EQ(ComputePeaks(c, &cancel, nullptr).status.errorCode, std::string(kErrPeaksCancelled));
  c.maxBuckets = 5;
  EXPECT_EQ(ComputePeaks(c, nullptr, nullptr).status.errorCode, std::string(kErrPeaksTooLarge));
}

TEST(AudioPeaksFile, AWavFileMatchesTheDefinition) {
  const std::string path = ::testing::TempDir() + "peaks_wav_" + UuidV4() + ".wav";
  WriteWavMono16(path, 16000, 16000 * 5);
  PeaksRequest r;
  InstallPeaksFileDecoder();
  r.kind = PeaksSourceKind::File;
  r.ref = path;
  r.bucketUs = 1000000;
  auto res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  ASSERT_EQ(res.value->bucketCount(), 5);
  // Each second ramps -10000..9998 over 16000 frames (/32768); bucket 0 has the spike.
  EXPECT_FLOAT_EQ(res.value->data[0], -10000.f / 32768.f);
  EXPECT_FLOAT_EQ(res.value->data[1], 32000.f / 32768.f);
  EXPECT_FLOAT_EQ(res.value->data[3], static_cast<float>((15999 * 20000 / 16000) - 10000) / 32768.f);
  std::remove(path.c_str());
}

// A video's audio track streams through the extractor into the accumulator;
// the same frames through the extractor's file path give the same peaks.
TEST(AudioPeaksVideo, TrackPeaksEqualThePeaksOfTheExtractedFile) {
  if (!Exists(Fixture("av_h264_aac.mp4"))) GTEST_SKIP();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_h264_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const std::string id = opened.value->id();
  const std::string spool = ::testing::TempDir() + "peaks_v_" + UuidV4() + ".f32";
  AudioExtractOptions eo;
  eo.targetSampleRate = 0;
  eo.channels = 2;
  AudioExtractResult er;
  ASSERT_TRUE(VideoAudioExtractor::Run(opened.value, eo, spool, nullptr, nullptr, &er).ok);
  std::vector<float> pcm(static_cast<size_t>(er.numSamples) * 2);
  {
    std::ifstream in(spool, std::ios::binary);
    in.read(reinterpret_cast<char*>(pcm.data()), static_cast<std::streamsize>(pcm.size() * 4));
  }
  std::remove(spool.c_str());
  PeaksAccumulator acc;
  PeaksOptions po;
  po.sampleRate = er.sampleRate;
  po.srcChannels = 2;
  po.outChannels = 2;
  po.bucketUs = 100000;
  ASSERT_TRUE(acc.Init(po).ok);
  ASSERT_TRUE(acc.Feed(pcm.data(), er.numSamples).ok);
  const PeaksData expect = acc.Finish();

  PeaksRequest r;
  r.kind = PeaksSourceKind::Video;
  r.ref = id;
  r.bucketUs = 100000;
  r.channels = 2;
  auto res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  EXPECT_EQ(res.value->data, expect.data);
  EXPECT_EQ(res.value->frames, expect.frames);
  EXPECT_EQ(res.value->startUs, er.mediaStartUs);

  // A range stops the extraction early and counts from the range start.
  r.channels = 1;
  r.fromUs = 1000000;
  r.toUs = 2000000;
  res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  EXPECT_EQ(res.value->channels, 1);
  EXPECT_EQ(res.value->bucketCount(), 10) << "frames " << res.value->frames << " rate "
                                           << res.value->sampleRate << " start "
                                           << res.value->startUs;

  // A video without audio is a source failure, not a crash.
  VideoRegistry::Instance().Release(id);
  auto silent = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("h264_720p_5s_b.mp4"));
  if (silent.ok()) {
    PeaksRequest s = r;
    s.ref = silent.value->id();
    s.fromUs = 0;
    s.toUs = -1;
    EXPECT_EQ(ComputePeaks(s, nullptr, nullptr).status.errorCode, std::string(kErrPeaksSource));
    VideoRegistry::Instance().Release(s.ref);
  }
}

// The memory bound with a real decode: half an hour of 16 kHz mono (a 57 MB
// file, 115 MB as float) is read through a 1 s bucket result of 14 KB. The
// accumulator's working set is the result; the resident set may not grow by
// the size of the decoded audio.
TEST(AudioPeaksMemory, AHalfHourFileNeedsOnlyTheResultNotTheSamples) {
  const std::string path = ::testing::TempDir() + "peaks_long_" + UuidV4() + ".wav";
  const int64_t frames = int64_t{16000} * 60 * 30;
  WriteWavMono16(path, 16000, frames);
  InstallPeaksFileDecoder();
  PeaksRequest r;
  r.kind = PeaksSourceKind::File;
  r.ref = path;
  r.bucketUs = 1000000;
  const size_t before = ResidentBytes();
  size_t high = before;
  // Sample the resident set while the decode runs.
  std::atomic<bool> stop{false};
  std::thread sampler([&] {
    while (!stop.load()) {
      high = std::max(high, ResidentBytes());
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  PeaksStats stats;
  auto res = ComputePeaks(r, nullptr, &stats);
  stop.store(true);
  sampler.join();
  std::remove(path.c_str());
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  EXPECT_EQ(res.value->bucketCount(), 1800);
  EXPECT_EQ(res.value->frames, frames);
  EXPECT_EQ(stats.decodedFrames, frames);
  EXPECT_LE(stats.workingBytes, res.value->byteLength() * 2 + 1024);
  EXPECT_EQ(res.value->byteLength(), size_t{1800} * 2 * sizeof(float));
  if (before > 0) {
    const size_t growth = high > before ? high - before : 0;
    EXPECT_LT(growth, size_t{24} * 1024 * 1024)
        << "resident set grew by " << growth / 1024 << " KiB while decoding "
        << frames * 4 / 1024 / 1024 << " MiB of PCM";
  }
}

// The peaks of a finished live buffer that dropped its first audio start where
// the audio it holds does (HeldAudioStartUs, where the extractor starts too),
// not at the first real sample of its timeline.
TEST(AudioPeaksVideo, ACappedLiveBufferStartsAtItsOldestAudio) {
  if (!Exists(Fixture("av_clicks_aac.mp4"))) GTEST_SKIP();
  auto live = CappedLive(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(live);
  const int64_t held = HeldAudioStartUs(*live);
  const int64_t firstReal = FirstRealAudioSampleUs(*live->audioTrack(),
                                                   live->audioTimeline()->startUs());
  ASSERT_GT(held, firstReal + 1000000) << "the spool dropped the first audio";
  AudioExtractOptions eo;
  eo.targetSampleRate = 0;
  eo.channels = 1;
  AudioExtractResult er;
  const std::string spool = ::testing::TempDir() + "peaks_capped_" + UuidV4() + ".f32";
  ASSERT_TRUE(VideoAudioExtractor::Run(live, eo, spool, nullptr, nullptr, &er).ok);
  std::remove(spool.c_str());
  PeaksRequest r;
  r.kind = PeaksSourceKind::Video;
  r.ref = live->id();
  r.bucketUs = 100000;
  r.channels = 1;
  auto res = ComputePeaks(r, nullptr, nullptr);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  EXPECT_EQ(res.value->startUs, held);
  EXPECT_EQ(res.value->startUs, er.mediaStartUs);
  EXPECT_EQ(res.value->frames, er.numSamples);
  VideoRegistry::Instance().Release(live->id());
}
