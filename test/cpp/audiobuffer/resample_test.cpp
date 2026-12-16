// PaResample: band-limited resampling (libswresample) and range copies of
// offline AudioBuffers. Built with and without HAVE_FFMPEG.

#include "AudioRegistry.h"
#include "PaResample.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

std::vector<float> Sine(double freq, int rate, size_t n, double amp = 0.5) {
  std::vector<float> v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = static_cast<float>(amp * std::sin(2.0 * M_PI * freq * i / rate));
  }
  return v;
}

double Rms(const std::vector<float>& v, size_t from, size_t to) {
  double s = 0;
  for (size_t i = from; i < to; ++i) s += static_cast<double>(v[i]) * v[i];
  return std::sqrt(s / static_cast<double>(to - from));
}

std::string IdFromJson(const std::string& json) {
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

class ResampleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "pa_resample_test";
    std::filesystem::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  std::string MakeBuffer(const std::vector<float>& v, int rate) {
    std::string json, code, msg;
    EXPECT_TRUE(pa_create_offline_from_samples(v.data(), v.size(), rate, 1, &json, &code, &msg))
        << code << " " << msg;
    return IdFromJson(json);
  }
  std::filesystem::path dir_;
};

}  // namespace

TEST_F(ResampleTest, ExactLengthAndAligned) {
  const auto in = Sine(1000, 48000, 48000);
  std::vector<float> out;
  std::string err;
  ASSERT_TRUE(pa_resample_mono(in.data(), in.size(), 48000, 16000, &out, &err)) << err;
  ASSERT_EQ(out.size(), 16000u);
  const auto ideal = Sine(1000, 16000, 16000);
  double maxErr = 0;
  for (size_t i = 64; i + 64 < out.size(); ++i) {
    maxErr = std::max(maxErr, std::fabs(static_cast<double>(out[i]) - ideal[i]));
  }
  EXPECT_LT(maxErr, 0.02) << "output lines up with the input (no filter delay)";

  ASSERT_TRUE(pa_resample_mono(in.data(), 441, 48000, 44100, &out, &err));
  EXPECT_EQ(out.size(), 405u) << "llround(441 * 44100 / 48000)";
}

TEST(OfflineResampleLength, TenFramesAt44100RoundToFourAt16000) {
  const float samples[10] = {};
  std::vector<float> out;
  std::string error;
  ASSERT_TRUE(pa_resample_mono(samples, 10, 44100, 16000, &out, &error)) << error;
  EXPECT_EQ(out.size(), 4u);
  ASSERT_TRUE(pa_resample_mono(samples, 1, 44100, 16000, &out, &error)) << error;
  EXPECT_TRUE(out.empty());
}

TEST(LiveResample, ChunkedFrameCountsMatchWholeBufferAndSamplesMatchAcrossBoundaries) {
  const auto origin = PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append);
  for (const auto [inputRate, outputRate] : {std::pair{44100, 16000}, std::pair{16000, 44100}}) {
    const auto input = Sine(440, inputRate, 10027);
    PaLiveEntry stream("live_stream", outputRate, 1, 2.0, "", false, 0, nullptr);
    PaLiveEntry once("live_once", outputRate, 1, 2.0, "", false, 0, nullptr);
    for (size_t offset = 0; offset < input.size();) {
      const auto count = std::min(size_t{1000}, input.size() - offset);
      stream.appendSamples(input.data() + offset, count, inputRate, origin);
      offset += count;
      EXPECT_EQ(stream.totalSamplesWritten, std::llround(double(offset) * outputRate / inputRate));
    }
    once.appendSamples(input.data(), input.size(), inputRate, origin);
    std::vector<float> offline;
    std::string error;
    ASSERT_TRUE(pa_resample_mono(input.data(), input.size(), inputRate, outputRate, &offline, &error))
        << error;
    EXPECT_EQ(stream.totalSamplesWritten, static_cast<int64_t>(offline.size()));
    const auto chunked = stream.snapshotRing();
    const auto single = once.snapshotRing();
    ASSERT_EQ(chunked.size(), single.size());
    for (size_t i = 0; i < chunked.size(); ++i) {
      EXPECT_NEAR(chunked[i], single[i], 1e-6f) << "frame " << i;
    }
  }
}

TEST(LiveResample, AnAbortedAppendKeepsTheAcceptedPhase) {
  const auto origin = PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append);
  PaLiveEntry live("live_backpressure", 4, 1, 1.0, "", false, 0, nullptr);
  const float input[] = {1, 2, 3, 4};
  live.appendSamples(input, 4, 4, origin);
  const int cursor = live.createCursorHandle();
  size_t written = 0;
  EXPECT_EQ(live.tryAppendSamples(input, 1, 10, origin, true, nullptr, &written),
            PaLiveEntry::AppendResult::APPENDED);
  EXPECT_EQ(written, 0u);  // no frame is due, even with a full ring
  const std::atomic<bool> abort{true};
  EXPECT_EQ(live.tryAppendSamples(input + 1, 1, 10, origin, true, &abort, &written),
            PaLiveEntry::AppendResult::CANCELLED);
  EXPECT_EQ(written, 0u);
  float drained[4];
  ASSERT_EQ(live.drainCursorInto(cursor, drained, 4), 4);
  EXPECT_EQ(live.tryAppendSamples(input + 1, 1, 10, origin, true, nullptr, &written),
            PaLiveEntry::AppendResult::APPENDED);
  EXPECT_EQ(written, 1u);
  ASSERT_EQ(live.drainCursorInto(cursor, drained, 1), 1);
  EXPECT_FLOAT_EQ(drained[0], 1.25f);
}

TEST(LiveResample, ABufferRateAppendStartsANewPhase) {
  const auto origin = PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append);
  PaLiveEntry live("live_rate_change", 4, 1, 1.0, "", false, 0, nullptr);
  const float input[] = {1, 2, 3};
  live.appendSamples(input, 1, 10, origin);
  EXPECT_EQ(live.totalSamplesWritten, 0);
  live.appendSamples(input + 1, 1, 4, origin);
  live.appendSamples(input + 2, 1, 10, origin);
  EXPECT_EQ(live.snapshotRing(), (std::vector<float>{2}));
}

TEST_F(ResampleTest, StreamDeliversBoundedBlocksThatAddUpToTheWholeOutput) {
  const auto in = Sine(440, 16000, 16000 * 12);  // 12 s -> 576000 frames at 48 kHz
  std::vector<float> whole;
  std::string err;
  ASSERT_TRUE(pa_resample_mono(in.data(), in.size(), 16000, 48000, &whole, &err)) << err;
  std::vector<float> joined;
  size_t blocks = 0;
  size_t biggest = 0;
  ASSERT_TRUE(pa_resample_stream(
      in.data(), in.size(), 1, 16000, 48000, -1,
      [&](const float* d, size_t n) {
        ++blocks;
        biggest = std::max(biggest, n);
        joined.insert(joined.end(), d, d + n);
        return true;
      },
      &err))
      << err;
  EXPECT_EQ(joined, whole);
  EXPECT_EQ(joined.size(), 576000u);
  EXPECT_GE(blocks, 3u) << "delivered in blocks, not as one vector";
  EXPECT_LE(biggest, 4u * 65536u) << "a block is bounded";
}

TEST_F(ResampleTest, StreamFiltersEveryChannelLikeTheMonoResampler) {
  const auto left = Sine(300, 22050, 22050 * 2);
  const auto right = Sine(1700, 22050, 22050 * 2, 0.3);
  std::vector<float> inter(left.size() * 2);
  for (size_t i = 0; i < left.size(); ++i) {
    inter[i * 2] = left[i];
    inter[i * 2 + 1] = right[i];
  }
  std::vector<float> l, r;
  std::string err;
  ASSERT_TRUE(pa_resample_mono(left.data(), left.size(), 22050, 48000, &l, &err)) << err;
  ASSERT_TRUE(pa_resample_mono(right.data(), right.size(), 22050, 48000, &r, &err)) << err;
  std::vector<float> out;
  ASSERT_TRUE(pa_resample_stream(
      inter.data(), left.size(), 2, 22050, 48000, -1,
      [&](const float* d, size_t n) {
        out.insert(out.end(), d, d + n * 2);
        return true;
      },
      &err))
      << err;
  ASSERT_EQ(out.size(), l.size() * 2);
  double worst = 0;
  for (size_t i = 0; i < l.size(); ++i) {
    worst = std::max(worst, std::fabs(static_cast<double>(out[i * 2]) - l[i]));
    worst = std::max(worst, std::fabs(static_cast<double>(out[i * 2 + 1]) - r[i]));
  }
  EXPECT_LT(worst, 1e-6);
}

TEST_F(ResampleTest, StreamHonoursAnExplicitLengthAndAStoppingSink) {
  const auto in = Sine(500, 8000, 8000);
  std::string err;
  size_t total = 0;
  ASSERT_TRUE(pa_resample_stream(
      in.data(), in.size(), 1, 8000, 12345, 20000, [&](const float*, size_t n) {
        total += n;
        return true;
      },
      &err));
  EXPECT_EQ(total, 20000u) << "padded to the length asked for";
  total = 0;
  ASSERT_TRUE(pa_resample_stream(
      in.data(), in.size(), 1, 8000, 12345, 100, [&](const float*, size_t n) {
        total += n;
        return true;
      },
      &err));
  EXPECT_EQ(total, 100u) << "trimmed to it";
  EXPECT_FALSE(pa_resample_stream(
      in.data(), in.size(), 1, 8000, 16000, -1, [](const float*, size_t) { return false; },
      &err));
}

TEST_F(ResampleTest, ContentAboveNewNyquistIsRemoved) {
  // 10 kHz cannot exist at 16 kHz (Nyquist 8 kHz). Linear interpolation folds
  // it back to 6 kHz; a band-limited resampler filters it out.
  const auto in = Sine(10000, 48000, 48000);
  std::vector<float> out;
  std::string err;
  ASSERT_TRUE(pa_resample_mono(in.data(), in.size(), 48000, 16000, &out, &err)) << err;
  const double ratio = Rms(out, 200, out.size() - 200) / Rms(in, 0, in.size());
  if (pa_resampler_is_band_limited()) {
    EXPECT_LT(ratio, 0.01) << "alias below -40 dB";
  } else {
    EXPECT_GT(ratio, 0.1) << "linear fallback keeps the alias (documented)";
  }
}

TEST_F(ResampleTest, RangeCopyAtSourceRate) {
  std::vector<float> ramp(32000);
  for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i);
  const std::string src = MakeBuffer(ramp, 16000);
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_offline_from_offline_range(src, 8000, 16000, 0, &id, &code, &msg))
      << code << " " << msg;
  auto e = pa_get_offline_entry(id);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->sampleRate, 16000);
  ASSERT_EQ(e->numSamples(), 8000);
  EXPECT_EQ(e->floatPtr()[0], 8000.f);
  EXPECT_EQ(e->floatPtr()[7999], 15999.f);
  pa_release_buffer(id);
  pa_release_buffer(src);
}

TEST_F(ResampleTest, RangeCopyResampled) {
  const std::string src = MakeBuffer(Sine(440, 48000, 96000), 48000);
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_offline_from_offline_range(src, 48000, -1, 16000, &id, &code, &msg))
      << code << " " << msg;
  auto e = pa_get_offline_entry(id);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->sampleRate, 16000);
  EXPECT_EQ(e->numSamples(), 16000);
  pa_release_buffer(id);
  pa_release_buffer(src);
}

// A stereo source: the range is in frames and the copy keeps both channels. Frame i
// holds (i, -i), so a copy that counted floats as frames or folded the channels
// shows up in the values.
TEST_F(ResampleTest, RangeCopyOfStereoKeepsWholeFramesAndChannels) {
  constexpr int kFrames = 16000;
  std::vector<float> lr(static_cast<size_t>(kFrames) * 2);
  for (int i = 0; i < kFrames; ++i) {
    lr[2 * i] = static_cast<float>(i);
    lr[2 * i + 1] = -static_cast<float>(i);
  }
  std::string json, code, msg;
  ASSERT_TRUE(pa_create_offline_from_samples(lr.data(), lr.size(), 16000, 2, &json, &code, &msg))
      << code << " " << msg;
  const std::string src = IdFromJson(json);
  std::string id;
  // An odd first frame in the second half of the buffer.
  ASSERT_TRUE(pa_create_offline_from_offline_range(src, 12001, 15000, 0, &id, &code, &msg))
      << code << " " << msg;
  auto e = pa_get_offline_entry(id);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->sampleRate, 16000);
  EXPECT_EQ(e->channelCount, 2);
  ASSERT_EQ(e->numSamples(), 2 * (15000 - 12001));
  EXPECT_EQ(e->floatPtr()[0], 12001.f);
  EXPECT_EQ(e->floatPtr()[1], -12001.f);
  EXPECT_EQ(e->floatPtr()[e->numSamples() - 2], 14999.f);
  EXPECT_EQ(e->floatPtr()[e->numSamples() - 1], -14999.f);
  // 2999 frames at 16 kHz = 187 437.5 us (floor).
  EXPECT_EQ(e->durationUs(), 187437);
  pa_release_buffer(id);

  // To the end of the buffer: the last frame is the source's last one.
  ASSERT_TRUE(pa_create_offline_from_offline_range(src, 15999, -1, 0, &id, &code, &msg))
      << code << " " << msg;
  e = pa_get_offline_entry(id);
  ASSERT_NE(e, nullptr);
  ASSERT_EQ(e->numSamples(), 2);
  EXPECT_EQ(e->floatPtr()[0], 15999.f);
  EXPECT_EQ(e->floatPtr()[1], -15999.f);
  pa_release_buffer(id);

  // Frames past the end of the stereo buffer (but inside its float count) are outside.
  EXPECT_FALSE(pa_create_offline_from_offline_range(src, 20000, 24000, 0, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  // A new rate needs mono, and says so.
  code.clear();
  msg.clear();
  EXPECT_FALSE(pa_create_offline_from_offline_range(src, 0, 8000, 8000, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_NE(msg.find("2 channels"), std::string::npos) << msg;
  pa_release_buffer(src);
}

TEST_F(ResampleTest, RangeErrors) {
  const std::string src = MakeBuffer(Sine(440, 16000, 1600), 16000);
  std::string id, code, msg;
  EXPECT_FALSE(pa_create_offline_from_offline_range("off_missing", 0, -1, 0, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_NOT_FOUND");
  EXPECT_FALSE(pa_create_offline_from_offline_range(src, 5000, 9000, 0, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  EXPECT_FALSE(pa_create_offline_from_offline_range(src, 100, 100, 0, &id, &code, &msg));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT");
  pa_release_buffer(src);
}

TEST_F(ResampleTest, FromSamplesResampled) {
  const auto in = Sine(440, 44100, 44100);
  std::string json, code, msg;
  ASSERT_TRUE(pa_create_offline_from_samples_resampled(in.data(), in.size(), 44100, 16000,
                                                       &json, &code, &msg))
      << code << " " << msg;
  EXPECT_NE(json.find("\"sampleRate\":16000"), std::string::npos) << json;
  EXPECT_NE(json.find("\"numSamples\":16000"), std::string::npos) << json;
  pa_release_buffer(IdFromJson(json));
}

// fullIfSpooled with a new rate moves like the same-rate path: the live id is
// invalidated and the offline copy is the resampled one.
TEST_F(ResampleTest, MoveLiveResampledInvalidatesLiveAndReleasesIntermediate) {
  const auto in = Sine(1000, 48000, 48000);
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(48000, 1, 2.0, "", false, 0, &id, &code, &msg)) << msg;
  ASSERT_TRUE(pa_append_samples_to_live(id, in.data(), in.size(), 48000, &code, &msg)) << msg;
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg)) << msg;

  std::string offlineId;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 16000, &offlineId, &code, &msg)) << msg;
  auto off = pa_get_offline_entry(offlineId);
  ASSERT_NE(off, nullptr);
  EXPECT_EQ(off->sampleRate, 16000);
  EXPECT_EQ(off->numSamples(), 16000);

  EXPECT_EQ(pa_get_live_entry(id), nullptr);
  std::vector<float> one(1, 0.f);
  code.clear();
  EXPECT_FALSE(pa_append_samples_to_live(id, one.data(), one.size(), 48000, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_TRUE(pa_release_buffer(offlineId));
  // Releasing the already moved live id is a harmless no-op.
  EXPECT_FALSE(pa_release_buffer(id));
  // The release leaves the id invalidated (not "not found") on every platform.
  EXPECT_TRUE(pa_is_live_invalidated(id));
}

TEST_F(ResampleTest, MoveLiveAtSameRateKeepsTransferredBuffer) {
  const auto in = Sine(1000, 16000, 16000);
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &code, &msg)) << msg;
  ASSERT_TRUE(pa_append_samples_to_live(id, in.data(), in.size(), 16000, &code, &msg)) << msg;
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg)) << msg;
  std::string offlineId;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &offlineId, &code, &msg)) << msg;
  auto off = pa_get_offline_entry(offlineId);
  ASSERT_NE(off, nullptr);
  EXPECT_EQ(off->sampleRate, 16000);
  EXPECT_EQ(pa_get_live_entry(id), nullptr);
  EXPECT_TRUE(pa_release_buffer(offlineId));
}
