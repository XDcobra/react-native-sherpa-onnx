// Audio peaks (E11): the accumulator's bucket rule against an independent
// assignment, merging in `buckets` mode, the memory bound for long inputs, the
// store's copy-into and the bridge. FFmpeg-free (files: audio_peaks_ffmpeg_test).

#include "AudioRegistry.h"
#include "SoCancel.h"
#include "peaks/PeaksAccumulator.h"
#include "peaks/PeaksBridge.h"
#include "peaks/PeaksCompute.h"
#include "peaks/PeaksRaster.h"
#include "image/ImageRegistry.h"
#include "peaks/PeaksStore.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::peaks;

namespace {

/** A deterministic signal with spikes, so every bucket's extremes are distinctive. */
std::vector<float> Noise(int64_t samples, uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> d(-1.0f, 1.0f);
  std::vector<float> v(static_cast<size_t>(samples));
  for (auto& x : v) x = d(rng);
  return v;
}

/**
 * Peaks the slow way: every frame gets its bucket from
 * `bucket = ceil((f + 1) * 1e6 / (bucketUs * rate)) - 1`, not from walking the
 * boundaries like the accumulator does.
 */
std::vector<float> Reference(const std::vector<float>& pcm, int src, int out, int rate,
                             int64_t bucketUs, int64_t first, int64_t last) {
  const int64_t frames = static_cast<int64_t>(pcm.size()) / src;
  last = std::min(last < 0 ? frames : last, frames);
  const __int128 per = static_cast<__int128>(bucketUs) * rate;
  std::vector<float> res;
  for (int64_t f = first; f < last; ++f) {
    const int64_t rel = f - first;
    const int64_t b = static_cast<int64_t>(((static_cast<__int128>(rel) + 1) * 1000000 + per - 1) / per) - 1;
    if (static_cast<size_t>((b + 1) * out * 2) > res.size()) {
      constexpr float kInf = std::numeric_limits<float>::infinity();
      while (static_cast<size_t>((b + 1) * out * 2) > res.size()) {
        for (int c = 0; c < out; ++c) {
          res.push_back(kInf);
          res.push_back(-kInf);
        }
      }
    }
    const float* fr = pcm.data() + f * src;
    float v[2];
    if (out == 1) {
      float acc = 0;
      for (int c = 0; c < src; ++c) acc += fr[c];
      v[0] = src == 1 ? fr[0] : acc / static_cast<float>(src);
    } else {
      v[0] = fr[0];
      v[1] = fr[src > 1 ? 1 : 0];
    }
    for (int c = 0; c < out; ++c) {
      float* p = &res[static_cast<size_t>(b * out * 2 + c * 2)];
      p[0] = std::min(p[0], v[c]);
      p[1] = std::max(p[1], v[c]);
    }
  }
  return res;
}

PeaksData Accumulate(const std::vector<float>& pcm, const PeaksOptions& o, int64_t chunk) {
  PeaksAccumulator acc;
  auto st = acc.Init(o);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  const int64_t frames = static_cast<int64_t>(pcm.size()) / o.srcChannels;
  for (int64_t at = 0; at < frames; at += chunk) {
    st = acc.Feed(pcm.data() + at * o.srcChannels, std::min(chunk, frames - at));
    EXPECT_TRUE(st.ok) << st.errorMessage;
  }
  return acc.Finish();
}

PeaksOptions Opts(int rate, int src, int out, int64_t bucketUs) {
  PeaksOptions o;
  o.sampleRate = rate;
  o.srcChannels = src;
  o.outChannels = out;
  o.bucketUs = bucketUs;
  return o;
}

std::string BufferOf(const std::vector<float>& samples, int rate, int channels) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), rate, channels,
                                             &json, &code, &msg))
      << code << " " << msg;
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

}  // namespace

TEST(AudioPeaksRule, MatchesAnIndependentAssignmentAtOddBucketLengths) {
  struct Case { int rate; int src; int out; int64_t bucketUs; int64_t chunk; };
  const Case cases[] = {
      {44100, 1, 1, 7777, 4096},   // 342.9 frames per bucket: boundaries drift
      {44100, 2, 1, 50000, 1000},  // whole frames
      {44100, 2, 2, 7777, 333},    // chunks that straddle every boundary
      {48000, 1, 2, 12345, 977},   // mono repeated into two channels
      {16000, 3, 1, 1000, 128},    // three channels averaged
      {8000, 2, 2, 125, 1},        // one frame per bucket, one frame per feed
  };
  for (const Case& c : cases) {
    const auto pcm = Noise(int64_t{c.rate} * c.src * 3, 1234 + c.rate);
    const PeaksData d = Accumulate(pcm, Opts(c.rate, c.src, c.out, c.bucketUs), c.chunk);
    const auto ref = Reference(pcm, c.src, c.out, c.rate, c.bucketUs, 0, -1);
    ASSERT_EQ(d.data.size(), ref.size()) << "rate " << c.rate << " bucketUs " << c.bucketUs;
    for (size_t i = 0; i < ref.size(); ++i) {
      ASSERT_EQ(d.data[i], ref[i]) << "rate " << c.rate << " bucketUs " << c.bucketUs << " at " << i;
    }
    EXPECT_EQ(d.frames, int64_t{c.rate} * 3);
    EXPECT_EQ(d.bucketUs, c.bucketUs);
  }
}

TEST(AudioPeaksRule, ChunkingNeverChangesTheResult) {
  const auto pcm = Noise(44100 * 2 * 2, 77);
  const PeaksData whole = Accumulate(pcm, Opts(44100, 2, 2, 7777), 1 << 20);
  for (int64_t chunk : {int64_t{1}, int64_t{7}, int64_t{511}, int64_t{4096}}) {
    EXPECT_EQ(Accumulate(pcm, Opts(44100, 2, 2, 7777), chunk).data, whole.data) << chunk;
  }
}

TEST(AudioPeaksRule, RangeSkipsAndStopsInFrames) {
  const auto pcm = Noise(44100 * 3, 5);
  PeaksOptions o = Opts(44100, 1, 1, 20000);
  o.skipFrames = 13230;  // 300 ms
  o.maxFrames = 39690;   // 900 ms
  const PeaksData d = Accumulate(pcm, o, 1000);
  const auto ref = Reference(pcm, 1, 1, 44100, 20000, 13230, 13230 + 39690);
  EXPECT_EQ(d.data, ref);
  EXPECT_EQ(d.frames, 39690);
  EXPECT_EQ(d.bucketCount(), 45);
}

TEST(AudioPeaksRule, AMonoSourceRepeatsAndMonoIsTheAverage) {
  const std::vector<float> lr = {1.0f, -1.0f, 0.5f, 0.25f, -0.5f, -0.25f, 0.0f, 1.0f};
  const PeaksData one = Accumulate(lr, Opts(1000, 2, 1, 4000), 8);
  ASSERT_EQ(one.bucketCount(), 1);
  EXPECT_EQ(one.data[0], -0.375f);  // (-0.5 + -0.25) / 2
  EXPECT_EQ(one.data[1], 0.5f);     // (0 + 1) / 2
  const PeaksData two = Accumulate(lr, Opts(1000, 2, 2, 4000), 8);
  EXPECT_EQ(two.data, (std::vector<float>{-0.5f, 1.0f, -1.0f, 1.0f}));
  const std::vector<float> mono = {0.1f, -0.2f, 0.3f, 0.0f};
  const PeaksData rep = Accumulate(mono, Opts(1000, 1, 2, 4000), 4);
  EXPECT_EQ(rep.data, (std::vector<float>{-0.2f, 0.3f, -0.2f, 0.3f}));
}

TEST(AudioPeaksRule, AShortLastBucketIsKeptAndABucketNeedsAFrame) {
  const auto pcm = Noise(1050, 3);  // 1.05 buckets of 1000 frames
  const PeaksData d = Accumulate(pcm, Opts(1000, 1, 1, 1000000), 1050);
  EXPECT_EQ(d.bucketCount(), 2);
  EXPECT_EQ(d.frames, 1050);
  PeaksAccumulator acc;
  // 500 µs at 1 kHz is half a frame.
  EXPECT_FALSE(acc.Init(Opts(1000, 1, 1, 500)).ok);
  EXPECT_EQ(acc.Init(Opts(1000, 1, 1, 500)).errorCode, std::string(kErrPeaksInvalid));
  EXPECT_FALSE(acc.Init(Opts(1000, 1, 3, 5000)).ok);
}

TEST(AudioPeaksRule, BucketStartFrameIsExactWithoutInt128) {
  EXPECT_EQ(BucketStartFrame(0, 20000, 16000), 0);
  EXPECT_EQ(BucketStartFrame(1, 20000, 16000), 320);
  // floor(12345 * 33333 * 44100 / 1000000) = 18146968
  EXPECT_EQ(BucketStartFrame(12345, 33333, 44100), 18146968);
  // floor(1e9 * 1e9 * 768000 / 1000000) = 768000000000000000
  EXPECT_EQ(BucketStartFrame(1000000000, 1000000000, 768000),
            int64_t{768000000000000000});
  PeaksAccumulator acc;
  // bucketUs * sampleRate < 1e6 must still be rejected without __int128.
  EXPECT_FALSE(acc.Init(Opts(48000, 1, 1, 20)).ok);
  EXPECT_EQ(acc.Init(Opts(48000, 1, 1, 20)).errorCode, std::string(kErrPeaksInvalid));
  EXPECT_TRUE(acc.Init(Opts(48000, 1, 1, 21)).ok);
}

TEST(AudioPeaksRule, InitRejectsBucketUsThatOverflowsSampleRateProduct) {
  PeaksAccumulator acc;
  const int64_t bucketUs =
      std::numeric_limits<int64_t>::max() / 48000 + 1;
  const auto st = acc.Init(Opts(48000, 1, 1, bucketUs));
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, std::string(kErrPeaksInvalid));
  EXPECT_NE(st.errorMessage.find("bucket length too large"), std::string::npos);
}

TEST(AudioPeaksFit, MergingTwoBucketsEqualsTheDoubledBucketLength) {
  const auto pcm = Noise(44100 * 4, 99);
  // 4 s at 7777 µs would be 515 buckets; 64 are allowed.
  PeaksOptions fit = Opts(44100, 1, 1, 7777);
  fit.maxBuckets = 64;
  fit.fitToMaxBuckets = true;
  const PeaksData d = Accumulate(pcm, fit, 3000);
  EXPECT_LE(d.bucketCount(), 64);
  EXPECT_GT(d.bucketCount(), 32);
  // 515 -> 258 -> 129 -> 65 (still over 64) -> 33: four doublings.
  EXPECT_EQ(d.bucketUs, 7777 * 16);
  // Exact: one pass at the final length gives the same buckets.
  const PeaksData direct = Accumulate(pcm, Opts(44100, 1, 1, d.bucketUs), 5000);
  EXPECT_EQ(d.data, direct.data);
  EXPECT_EQ(d.frames, direct.frames);
}

TEST(AudioPeaksFit, MergingKeepsTheOpenBucketWhenTheCountIsOdd) {
  // Feed just past the limit one frame at a time: after every feed the data
  // must equal the one-pass result at the current length.
  const auto pcm = Noise(8000, 12);
  PeaksOptions fit = Opts(1000, 1, 2, 1000);
  fit.maxBuckets = 3;
  fit.fitToMaxBuckets = true;
  PeaksAccumulator acc;
  ASSERT_TRUE(acc.Init(fit).ok);
  for (int64_t i = 0; i < 8000; ++i) {
    ASSERT_TRUE(acc.Feed(pcm.data() + i, 1).ok);
  }
  const PeaksData d = acc.Finish();
  EXPECT_LE(d.bucketCount(), 3);
  PeaksOptions one = Opts(1000, 1, 2, d.bucketUs);
  EXPECT_EQ(d.data, Accumulate(pcm, one, 8000).data);
  // One frame per bucket doubles up to 4096 frames: 8000 frames are 2 buckets.
  EXPECT_EQ(d.bucketUs, 4096000);
  EXPECT_EQ(d.bucketCount(), 2);
}

TEST(AudioPeaksFit, WithoutFitTooManyBucketsFail) {
  const auto pcm = Noise(8000, 1);
  PeaksOptions o = Opts(1000, 1, 1, 1000);
  o.maxBuckets = 4;
  PeaksAccumulator acc;
  ASSERT_TRUE(acc.Init(o).ok);
  auto st = acc.Feed(pcm.data(), 8000);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, std::string(kErrPeaksTooLarge));
}

// The memory bound: the working set is the result and nothing else, so it does
// not grow with the length of the input in `buckets` mode, and grows only with
// the bucket count in `bucketUs` mode.
TEST(AudioPeaksMemory, FitModeWorkingSetIsTheSameForOneMinuteAndOneHour) {
  auto working = [](int64_t seconds) {
    PeaksOptions o = Opts(48000, 2, 2, 20000);
    o.maxBuckets = 2000;
    o.fitToMaxBuckets = true;
    o.expectedBuckets = 2000;
    PeaksAccumulator acc;
    EXPECT_TRUE(acc.Init(o).ok);
    std::vector<float> block(48000 * 2 * 10);  // 10 s per feed
    for (size_t i = 0; i < block.size(); ++i) block[i] = std::sin(static_cast<float>(i) * 0.01f);
    for (int64_t s = 0; s < seconds; s += 10) EXPECT_TRUE(acc.Feed(block.data(), 480000).ok);
    const size_t bytes = acc.workingBytes();
    const PeaksData d = acc.Finish();
    EXPECT_LE(d.bucketCount(), 2000);
    return bytes;
  };
  const size_t minute = working(60);
  const size_t tenHours = working(3600);
  EXPECT_EQ(minute, tenHours);
  // 2000 buckets x 2 channels x (min, max) floats, plus the accumulator.
  EXPECT_LE(tenHours, size_t{2000} * 4 * sizeof(float) + 1024);
}

TEST(AudioPeaksMemory, BucketLengthModeGrowsWithBucketsOnlyNotWithSamples) {
  // One hour of stereo at 48 kHz in 1 s buckets: 3600 buckets, 28.8 KB (+ one
  // vector growth); the 691 MB of samples never exist.
  PeaksOptions o = Opts(48000, 2, 2, 1000000);
  PeaksAccumulator acc;
  ASSERT_TRUE(acc.Init(o).ok);
  std::vector<float> block(48000 * 2 * 10, 0.25f);
  for (int s = 0; s < 3600; s += 10) ASSERT_TRUE(acc.Feed(block.data(), 480000).ok);
  const size_t bytes = acc.workingBytes();
  const PeaksData d = acc.Finish();
  EXPECT_EQ(d.bucketCount(), 3600);
  const size_t result = d.byteLength();
  EXPECT_EQ(result, size_t{3600} * 4 * sizeof(float));
  EXPECT_LE(bytes, 2 * result + 1024);
}

TEST(AudioPeaksStore, CopyIntoWritesSlicesAndMergedZoomLevels) {
  PeaksData d;
  d.channels = 2;
  d.sampleRate = 1000;
  d.bucketUs = 1000;
  const int n = 10;
  for (int b = 0; b < n; ++b) {
    d.data.push_back(-static_cast<float>(b));        // min L
    d.data.push_back(static_cast<float>(b));         // max L
    d.data.push_back(-static_cast<float>(b) * 2);    // min R
    d.data.push_back(static_cast<float>(b) * 2);     // max R
  }
  float out[40] = {};
  std::string code, msg;
  EXPECT_EQ(CopyPeaksInto(d, 2, 3, 1, out, 40, &code, &msg), 3);
  EXPECT_EQ(out[0], -2.f);
  EXPECT_EQ(out[11], 8.f);  // bucket 4, max R
  // merge 4: groups [0..3] [4..7] [8..9]
  EXPECT_EQ(CopyPeaksInto(d, 0, 10, 4, out, 40, &code, &msg), 3);
  EXPECT_EQ(out[0], -3.f);
  EXPECT_EQ(out[1], 3.f);
  EXPECT_EQ(out[3], 6.f);
  EXPECT_EQ(out[8], -9.f);  // last group is shorter
  EXPECT_EQ(out[11], 18.f);
  // Past the end copies nothing; a too-small destination fails and names why.
  EXPECT_EQ(CopyPeaksInto(d, 10, 5, 1, out, 40, &code, &msg), 0);
  EXPECT_EQ(CopyPeaksInto(d, 0, 10, 1, out, 8, &code, &msg), -1);
  EXPECT_EQ(code, std::string(kErrPeaksInvalid));
  EXPECT_EQ(CopyPeaksInto(d, -1, 1, 1, out, 40, &code, &msg), -1);
}

TEST(AudioPeaksBuffer, ComputesFromAnAudioBufferInPlaceAndRespectsRanges) {
  const auto mono = Noise(16000 * 2, 8);
  const std::string id = BufferOf(mono, 16000, 1);
  PeaksRequest r;
  r.kind = PeaksSourceKind::Buffer;
  r.ref = id;
  r.bucketUs = 100000;
  PeaksStats stats;
  auto res = ComputePeaks(r, nullptr, &stats);
  ASSERT_TRUE(res.ok()) << res.status.errorMessage;
  EXPECT_EQ(res.value->bucketCount(), 20);
  EXPECT_EQ(res.value->data, Reference(mono, 1, 1, 16000, 100000, 0, -1));
  EXPECT_EQ(res.value->durationUs(), 2000000);
  EXPECT_GT(stats.computeMicros, 0);

  r.fromUs = 500000;
  r.toUs = 1500000;
  res = ComputePeaks(r, nullptr, &stats);
  ASSERT_TRUE(res.ok());
  EXPECT_EQ(res.value->startUs, 500000);
  EXPECT_EQ(res.value->data, Reference(mono, 1, 1, 16000, 100000, 8000, 24000));

  // buckets mode: the buffer's length is exact, so the count is what was asked.
  PeaksRequest b;
  b.kind = PeaksSourceKind::Buffer;
  b.ref = id;
  b.buckets = 50;
  res = ComputePeaks(b, nullptr, &stats);
  ASSERT_TRUE(res.ok());
  EXPECT_EQ(res.value->bucketCount(), 50);
  EXPECT_EQ(res.value->bucketUs, 40000);

  // Stereo buffers read as two channels.
  std::vector<float> lr;
  for (int i = 0; i < 4000; ++i) {
    lr.push_back(0.5f);
    lr.push_back(-0.25f);
  }
  PeaksRequest s;
  s.kind = PeaksSourceKind::Buffer;
  s.ref = BufferOf(lr, 8000, 2);
  s.bucketUs = 250000;
  s.channels = 2;
  res = ComputePeaks(s, nullptr, nullptr);
  ASSERT_TRUE(res.ok());
  EXPECT_EQ(res.value->channels, 2);
  EXPECT_EQ(res.value->data[0], 0.5f);
  EXPECT_EQ(res.value->data[2], -0.25f);
}

TEST(AudioPeaksBuffer, RejectsBadRequests) {
  const std::string id = BufferOf(Noise(8000, 2), 8000, 1);
  PeaksRequest r;
  r.kind = PeaksSourceKind::Buffer;
  r.ref = id;
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksInvalid))
      << "neither bucketUs nor buckets";
  r.bucketUs = 1000;
  r.buckets = 10;
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksInvalid))
      << "both";
  r.buckets = 0;
  r.channels = 3;
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksInvalid));
  r.channels = 1;
  r.fromUs = 500;
  r.toUs = 400;
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksInvalid));
  r.fromUs = 0;
  r.toUs = -1;
  r.ref = "off_missing";
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksSource));
  r.ref = id;
  r.maxBuckets = 3;
  EXPECT_EQ(ComputePeaks(r, nullptr, nullptr).status.errorCode, std::string(kErrPeaksTooLarge));
}

TEST(AudioPeaksBuffer, CancelStopsTheComputation) {
  const std::string id = BufferOf(Noise(48000 * 4, 4), 48000, 1);
  PeaksRequest r;
  r.kind = PeaksSourceKind::Buffer;
  r.ref = id;
  r.bucketUs = 10000;
  std::atomic<bool> cancel{true};
  EXPECT_EQ(ComputePeaks(r, &cancel, nullptr).status.errorCode, std::string(kErrPeaksCancelled));
}

TEST(AudioPeaksBridge, ComputeReportsItsSizeAndTheStoreHoldsTheData) {
  const std::string id = BufferOf(Noise(16000 * 3, 21), 16000, 1);
  auto num = [](const std::string& json, const char* key) {
    const auto at = json.find(std::string("\"") + key + "\":");
    EXPECT_NE(at, std::string::npos) << key << " in " << json;
    return std::stod(json.substr(at + std::string(key).size() + 3));
  };
  const std::string json = bridge::Compute(0, id, {1, 100000, 0, 0, -1, 0}, "op1");
  EXPECT_EQ(num(json, "bucketCount"), 30);
  EXPECT_EQ(num(json, "byteLength"), 30 * 2 * 4);
  EXPECT_EQ(num(json, "bucketUs"), 100000);
  EXPECT_EQ(num(json, "channels"), 1);
  EXPECT_EQ(num(json, "durationUs"), 3000000);
  EXPECT_GE(num(json, "computeMs"), 0);
  EXPECT_GE(num(json, "storeBytes"), 240);
  const auto at = json.find("pk_");
  ASSERT_NE(at, std::string::npos);
  const std::string pid = json.substr(at, json.find('"', at) - at);
  EXPECT_TRUE(PeaksStore::Instance().Get(pid));
  EXPECT_NE(bridge::Release(pid).find("true"), std::string::npos);
  EXPECT_FALSE(PeaksStore::Instance().Get(pid));
  EXPECT_NE(bridge::Release(pid).find("false"), std::string::npos);
  const std::string bad = bridge::Compute(0, id, {1, 0, 0, 0, -1, 0}, "");
  EXPECT_NE(bad.find(kErrPeaksInvalid), std::string::npos);
  EXPECT_NE(bridge::Compute(7, id, {1, 1000, 0, 0, -1, 0}, "").find("errorCode"), std::string::npos);
}

// A cancel can arrive before its call registered (the platform queued the
// call, or was still copying its file source): the call starts cancelled
// instead of decoding everything and resolving.
TEST(AudioPeaksBridge, ACancelBeforeTheCallStartsCancelsIt) {
  const std::string id = BufferOf(Noise(16000 * 3, 22), 16000, 1);
  sherpaonnx::cancel::Cancel("early_op");
  const std::string json = bridge::Compute(0, id, {1, 100000, 0, 0, -1, 0}, "early_op");
  EXPECT_NE(json.find(kErrPeaksCancelled), std::string::npos) << json;
  // Once: the same id later (never reused by JS, but the tombstone is gone).
  const std::string again = bridge::Compute(0, id, {1, 100000, 0, 0, -1, 0}, "early_op");
  EXPECT_EQ(again.find("errorCode"), std::string::npos) << again;
  const auto at = again.find("pk_");
  ASSERT_NE(at, std::string::npos);
  bridge::Release(again.substr(at, again.find('"', at) - at));
}

// ---- Drawing (PeaksRaster) ----

namespace {

PeaksData Ramp(int channels, int buckets) {
  PeaksData d;
  d.channels = channels;
  d.sampleRate = 1000;
  d.bucketUs = 1000;
  for (int b = 0; b < buckets; ++b) {
    const float a = static_cast<float>(b + 1) / static_cast<float>(buckets);
    for (int c = 0; c < channels; ++c) {
      d.data.push_back(-a * (c == 0 ? 1.f : 0.5f));
      d.data.push_back(a * (c == 0 ? 1.f : 0.5f));
    }
  }
  return d;
}

RasterOptions Geometry(int w, int h, int64_t per, int images = 1) {
  RasterOptions o;
  o.width = w;
  o.height = h;
  o.bucketsPerImage = per;
  o.images = images;
  return o;
}

bool IsWave(const std::vector<uint8_t>& px, int w, int x, int y, const RasterOptions& o) {
  const uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 3];
  return p[0] == o.wave[0] && p[1] == o.wave[1] && p[2] == o.wave[2];
}

int Lit(const std::vector<uint8_t>& px, int w, int h, int x, const RasterOptions& o) {
  int n = 0;
  for (int y = 0; y < h; ++y) n += IsWave(px, w, x, y, o) ? 1 : 0;
  return n;
}

}  // namespace

TEST(AudioPeaksRaster, EachColumnSpansItsBucketsFromTheHighestToTheLowestSample) {
  const PeaksData d = Ramp(1, 8);
  RasterOptions o = Geometry(8, 40, 8);
  const auto px = RasterizeImage(d, o, 0);
  ASSERT_EQ(px.size(), size_t{8 * 40 * 3});
  // Bucket x has amplitude (x+1)/8 of half the height (20): lit rows are
  // 20 - round(a*20) .. 20 + round(a*20) - 1 (max and min mirrored).
  for (int x = 0; x < 8; ++x) {
    const int a = static_cast<int>(std::lround((x + 1) / 8.0 * 20.0));
    EXPECT_EQ(Lit(px, 8, 40, x, o), 2 * a) << "column " << x;
    EXPECT_TRUE(IsWave(px, 8, x, 20 - a, o)) << "top of column " << x;
    EXPECT_TRUE(IsWave(px, 8, x, 20 + a - 1, o)) << "bottom of column " << x;
  }
  // Everything else is the background.
  EXPECT_FALSE(IsWave(px, 8, 0, 0, o));
  EXPECT_EQ(px[0], o.background[0]);
}

TEST(AudioPeaksRaster, ColumnsMergeSeveralBucketsAndImagesStartWhereThePreviousEnds) {
  const PeaksData d = Ramp(1, 16);
  // 4 columns per image of 8 buckets: 2 buckets per column; image 1 starts at bucket 8.
  RasterOptions o = Geometry(4, 32, 8, 2);
  const auto first = RasterizeImage(d, o, 0);
  const auto second = RasterizeImage(d, o, 1);
  // Column 0 of image 0 merges buckets 0..1: amplitude 2/16 -> 16 * 0.125 = 2 rows each side.
  EXPECT_EQ(Lit(first, 4, 32, 0, o), 4);
  // Column 3 of image 1 merges buckets 14..15: full scale, 16 rows each side.
  EXPECT_EQ(Lit(second, 4, 32, 3, o), 32);
  // The second image is louder than the first everywhere.
  for (int x = 0; x < 4; ++x) EXPECT_GT(Lit(second, 4, 32, x, o), Lit(first, 4, 32, x, o));
}

TEST(AudioPeaksRaster, SilenceIsAFlatLineAndTheEndIsBackground) {
  PeaksData d;
  d.channels = 1;
  d.sampleRate = 1000;
  d.bucketUs = 1000;
  d.data = {0.f, 0.f, 0.f, 0.f};  // two silent buckets
  RasterOptions o = Geometry(4, 20, 4);  // the image is longer than the data
  const auto px = RasterizeImage(d, o, 0);
  EXPECT_EQ(Lit(px, 4, 20, 0, o), 1);
  EXPECT_EQ(Lit(px, 4, 20, 1, o), 1);
  EXPECT_EQ(Lit(px, 4, 20, 2, o), 0) << "past the last bucket";
  EXPECT_EQ(Lit(px, 4, 20, 3, o), 0);
  // An image that starts past the end is background only.
  RasterOptions late = Geometry(4, 20, 4, 2);
  const auto none = RasterizeImage(d, late, 1);
  for (int x = 0; x < 4; ++x) EXPECT_EQ(Lit(none, 4, 20, x, late), 0);
}

TEST(AudioPeaksRaster, StereoDrawsLeftAboveRightInLanes) {
  const PeaksData d = Ramp(2, 4);
  RasterOptions o = Geometry(4, 40, 4);
  const auto px = RasterizeImage(d, o, 0);
  // Last column: left is full scale in the top lane (rows 0..19), right half scale in the bottom lane.
  EXPECT_TRUE(IsWave(px, 4, 3, 0, o));
  EXPECT_TRUE(IsWave(px, 4, 3, 19, o));
  EXPECT_FALSE(IsWave(px, 4, 3, 20, o)) << "the lane edge between the channels";
  EXPECT_TRUE(IsWave(px, 4, 3, 30, o)) << "right channel around its middle";
  int bottom = 0;
  for (int y = 20; y < 40; ++y) bottom += IsWave(px, 4, 3, y, o) ? 1 : 0;
  EXPECT_EQ(bottom, 10);
  // The gain scales the drawing.
  o.gain = 0.5f;
  const auto half = RasterizeImage(d, o, 0);
  EXPECT_EQ(Lit(half, 4, 40, 3, o), 10 + 6);
}

TEST(AudioPeaksRaster, ImagesGoIntoOneImageBufferShownLikeThumbnails) {
  const PeaksData d = Ramp(1, 12);
  RasterOptions o = Geometry(6, 24, 4, 3);
  std::string id;
  auto st = RasterizePeaks(d, o, &id);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  for (int i = 0; i < 3; ++i) {
    auto pin = reg.PinFrame(id, i);
    ASSERT_NE(pin.data(), nullptr) << i;
    EXPECT_EQ(pin.width(), 6);
    EXPECT_EQ(pin.height(), 24);
    const auto ref = RasterizeImage(d, o, i);
    EXPECT_EQ(std::vector<uint8_t>(pin.data(), pin.data() + ref.size()), ref) << i;
  }
  EXPECT_TRUE(reg.Release(id));
  // Bad geometry is refused before anything is made.
  RasterOptions bad = o;
  bad.height = 1;
  PeaksData stereo = Ramp(2, 4);
  EXPECT_FALSE(RasterizePeaks(stereo, bad, &id).ok);
  bad = o;
  bad.bucketsPerImage = 0;
  EXPECT_EQ(RasterizePeaks(d, bad, &id).errorCode, std::string(kErrPeaksInvalid));
}

TEST(AudioPeaksBridge, RenderImageAnswersTheBufferAndRefusesReleasedPeaks) {
  const std::string buf = BufferOf(Noise(8000, 5), 8000, 1);
  const std::string json = bridge::Compute(0, buf, {1, 100000, 0, 0, -1, 0}, "");
  const auto at = json.find("pk_");
  ASSERT_NE(at, std::string::npos);
  const std::string pid = json.substr(at, json.find('"', at) - at);
  // X-16: the colours cross as the caller's strings, parsed natively.
  const std::string img = bridge::RenderImage(pid, {0, 5, 2, 40, 16, 0.1}, "#f00", "#112233");
  EXPECT_NE(img.find("imageBufferId"), std::string::npos) << img;
  EXPECT_NE(img.find("\"images\":2"), std::string::npos);
  const auto ib = img.find("img_");
  ASSERT_NE(ib, std::string::npos);
  const std::string imgId = img.substr(ib, img.find('"', ib) - ib);
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  {
    auto pin = reg.PinFrame(imgId, 0);
    ASSERT_NE(pin.data(), nullptr);
    const uint8_t* p = pin.data();
    int wave = 0;
    int background = 0;
    for (int i = 0; i < pin.width() * pin.height(); ++i) {
      if (p[i * 3] == 0xff && p[i * 3 + 1] == 0 && p[i * 3 + 2] == 0) ++wave;
      if (p[i * 3] == 0x11 && p[i * 3 + 1] == 0x22 && p[i * 3 + 2] == 0x33) ++background;
    }
    EXPECT_GT(wave, 0) << "the wave is drawn in #f00";
    EXPECT_GT(background, 0) << "the background is #112233";
  }
  EXPECT_TRUE(reg.Release(imgId));
  EXPECT_NE(bridge::RenderImage(pid, {0, 5}, "#f00", "#000").find(kErrPeaksInvalid),
            std::string::npos);
  const std::string alpha = bridge::RenderImage(pid, {0, 5, 2, 40, 16, 1}, "#ff000080", "#000");
  EXPECT_NE(alpha.find(kErrPeaksInvalid), std::string::npos) << alpha;
  EXPECT_NE(alpha.find("waveColor has no alpha: use '#rgb' or '#rrggbb'"), std::string::npos)
      << alpha;
  const std::string word = bridge::RenderImage(pid, {0, 5, 2, 40, 16, 1}, "#f00", "black");
  EXPECT_NE(word.find(kErrPeaksInvalid), std::string::npos) << word;
  EXPECT_NE(word.find("backgroundColor must be '#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'"),
            std::string::npos)
      << word;
  bridge::Release(pid);
  EXPECT_NE(bridge::RenderImage(pid, {0, 5, 2, 40, 16, 1}, "#000", "#000").find(kErrPeaksNotFound),
            std::string::npos);
}
