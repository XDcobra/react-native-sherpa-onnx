// Time-stretch and pitch in the native mixer (E22): duration exactness, pitch
// preserved (FFT peak), transient smearing, resampling for keepPitch false,
// live speed changes and seeks inside a stretched clip. Sources are
// AudioBuffers at the mix rate, no FFmpeg.

#include "AudioRegistry.h"
#include "mix/AudioMixer.h"
#include "mix/MixEngine.h"
#include "mix/MixPlan.h"
#include "mix/MixRender.h"
#include "mix/MixSource.h"
#include "mix/MixStretch.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::mix;

namespace {

constexpr int kRate = 48000;
constexpr double kPi = 3.14159265358979323846;

std::string Buffer(const std::vector<float>& samples, int rate = kRate, int channels = 1) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), rate,
                                             channels, &json, &code, &msg))
      << code << " " << msg;
  const auto at = json.find("off_");
  return json.substr(at, json.find('"', at) - at);
}

std::vector<float> Sine(int64_t frames, double hz, float amp = 0.5f) {
  std::vector<float> v(static_cast<size_t>(frames));
  for (int64_t i = 0; i < frames; ++i) {
    v[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2 * kPi * hz * i / kRate));
  }
  return v;
}

/** Silence with one windowed 1 kHz burst of `len` frames at `at`. */
std::vector<float> Burst(int64_t frames, int64_t at, int64_t len, double hz = 1000.0) {
  std::vector<float> v(static_cast<size_t>(frames), 0.f);
  for (int64_t i = 0; i < len; ++i) {
    const double w = 0.5 - 0.5 * std::cos(2 * kPi * (i + 0.5) / len);
    v[static_cast<size_t>(at + i)] =
        static_cast<float>(0.8 * w * std::sin(2 * kPi * hz * i / kRate));
  }
  return v;
}

Clip BufferClip(const std::string& id, const std::string& buffer, int64_t startUs) {
  Clip c;
  c.id = id;
  c.source.kind = SourceKind::Buffer;
  c.source.ref = buffer;
  c.startUs = startUs;
  return c;
}

MixPlan MonoPlan(const Clip& c) {
  MixPlan p;
  p.channels = 1;
  p.clips = {c};
  return p;
}

CompiledPtr Compile(const MixPlan& plan) {
  SourceStore store(plan.sampleRate, 2, "");
  auto r = PrepareMix(plan, &store, nullptr);
  EXPECT_TRUE(r.ok()) << r.status.errorCode << " " << r.status.errorMessage;
  return r.value;
}

std::vector<float> RenderAll(const CompiledMix& m) {
  std::vector<float> out(static_cast<size_t>(m.frames * m.channels));
  RenderMix(m, 0, static_cast<int>(m.frames), out.data());
  return out;
}

/** Energy centroid (frame) of `x` between `from` and `to`. */
double Centroid(const std::vector<float>& x, int64_t from, int64_t to) {
  double sw = 0;
  double sx = 0;
  for (int64_t i = from; i < to; ++i) {
    const double e = static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
    sw += e;
    sx += e * static_cast<double>(i);
  }
  return sw > 0 ? sx / sw : -1.0;
}

void Fft(std::vector<std::complex<double>>* a) {
  const size_t n = a->size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap((*a)[i], (*a)[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const double ang = -2 * kPi / static_cast<double>(len);
    const std::complex<double> wl(std::cos(ang), std::sin(ang));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> w(1);
      for (size_t k = 0; k < len / 2; ++k) {
        const auto u = (*a)[i + k];
        const auto v = (*a)[i + k + len / 2] * w;
        (*a)[i + k] = u + v;
        (*a)[i + k + len / 2] = u - v;
        w *= wl;
      }
    }
  }
}

/** Frequency (Hz) of the strongest FFT peak of 16384 frames from `from`, Hann windowed. */
double PeakHz(const std::vector<float>& x, int64_t from) {
  const size_t n = 16384;
  std::vector<std::complex<double>> a(n);
  for (size_t i = 0; i < n; ++i) {
    const double w = 0.5 - 0.5 * std::cos(2 * kPi * static_cast<double>(i) / n);
    a[i] = static_cast<double>(x[static_cast<size_t>(from) + i]) * w;
  }
  Fft(&a);
  size_t best = 1;
  for (size_t i = 1; i < n / 2; ++i) {
    if (std::abs(a[i]) > std::abs(a[best])) best = i;
  }
  // Parabolic interpolation of the log magnitude.
  const double l = std::log(std::abs(a[best - 1]) + 1e-12);
  const double c = std::log(std::abs(a[best]) + 1e-12);
  const double r = std::log(std::abs(a[best + 1]) + 1e-12);
  const double d = 0.5 * (l - r) / (l - 2 * c + r);
  return (static_cast<double>(best) + d) * kRate / static_cast<double>(n);
}

}  // namespace

TEST(AudioMixStretchPlan, AcceptsSpeedInRangeAndRejectsTheRest) {
  Clip c = BufferClip("a", "off_a", 0);
  for (double s : {0.25, 0.5, 1.0, 3.9, 4.0}) {
    c.speed = s;
    EXPECT_TRUE(ValidateMixPlan(MonoPlan(c)).ok) << s;
  }
  c.keepPitch = false;
  EXPECT_TRUE(ValidateMixPlan(MonoPlan(c)).ok);
  for (double s : {0.2, 4.01, 0.0, -1.0, std::nan(""), HUGE_VAL}) {
    c.speed = s;
    EXPECT_EQ(ValidateMixPlan(MonoPlan(c)).errorCode, kErrMixInvalidPlan) << s;
  }
}

TEST(AudioMixStretchPlan, WireKeepsSpeedAndKeepPitch) {
  Clip c = BufferClip("a", "off_a", 0);
  c.speed = 0.75;
  c.keepPitch = false;
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(MonoPlan(c), &nums, &strs);
  MixPlan q;
  ASSERT_TRUE(DecodeMixPlanWire(nums, strs, &q).ok);
  EXPECT_DOUBLE_EQ(q.clips[0].speed, 0.75);
  EXPECT_FALSE(q.clips[0].keepPitch);
}

TEST(AudioMixStretch, ClipCoversItsLengthOverSpeedSampleExact) {
  const std::string a = Buffer(Sine(2 * kRate, 440.0));
  struct Case {
    double speed;
    bool keepPitch;
    int64_t sourceInUs;
    int64_t sourceOutUs;
    int64_t startUs;
    int64_t frames;  // timeline length of the clip
  };
  const Case cases[] = {
      {0.5, true, 0, -1, 0, 192000},
      {2.0, true, 0, -1, 0, 48000},
      {1.5, true, 0, -1, 0, 64000},
      {0.25, true, 0, -1, 0, 384000},
      {4.0, true, 0, -1, 0, 24000},
      {0.5, true, 500'000, 1'500'000, 250'000, 96000},
      {2.0, false, 500'000, 1'500'000, 250'000, 24000},
      {0.8, false, 0, 1'000'000, 100'000, 60000},
  };
  for (const Case& k : cases) {
    Clip c = BufferClip("s", a, k.startUs);
    c.speed = k.speed;
    c.keepPitch = k.keepPitch;
    c.sourceInUs = k.sourceInUs;
    c.sourceOutUs = k.sourceOutUs;
    auto m = Compile(MonoPlan(c));
    ASSERT_TRUE(m);
    const int64_t start = k.startUs * kRate / 1000000;
    EXPECT_EQ(m->frames, start + k.frames) << "speed " << k.speed;
    EXPECT_EQ(m->clips[0].start, start);
    EXPECT_EQ(m->clips[0].end - m->clips[0].start, k.frames);
    const auto out = RenderAll(*m);
    // Silent before the clip, sounding in its first and last 20 ms, and the
    // very last frame is part of the clip (nothing is cut short or padded).
    for (int64_t i = 0; i < start; ++i) ASSERT_EQ(out[static_cast<size_t>(i)], 0.f) << i;
    double head = 0;
    double tail = 0;
    for (int64_t i = 0; i < 960; ++i) {
      head += std::fabs(out[static_cast<size_t>(start + i)]);
      tail += std::fabs(out[static_cast<size_t>(m->frames - 1 - i)]);
    }
    EXPECT_GT(head / 960, 0.05) << "speed " << k.speed;
    EXPECT_GT(tail / 960, 0.05) << "speed " << k.speed;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, LatencyIsCompensatedSoEventsStayOnTheTimeline) {
  // A burst 1.0 s into a 2 s source; at speed s it must sit at 1.0 s / s
  // (+ the clip's start) on the timeline, within 1 ms.
  const std::string a = Buffer(Burst(2 * kRate, kRate, 2400));
  for (double s : {0.25, 0.5, 0.8, 1.5, 2.0, 3.0}) {
    for (bool kp : {true, false}) {
      Clip c = BufferClip("s", a, 300'000);
      c.speed = s;
      c.keepPitch = kp;
      auto m = Compile(MonoPlan(c));
      const auto out = RenderAll(*m);
      const double want = 0.3 * kRate + (kRate + 1200.0) / s;
      const double got = Centroid(out, 0, m->frames);
      // The stretcher smears at the extremes (a few ms at 0.25x and 3-4x);
      // between 0.5x and 2x the event is within 1 ms.
      const double tol = (s >= 0.5 && s <= 2.0) || !kp ? 48.0 : 240.0;
      EXPECT_NEAR(got, want, tol) << "speed " << s << (kp ? " stretch" : " resample");
    }
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, SilenceInTheSourceStaysAGapAtEverySpeed) {
  // Burst, 1 s of digital silence, burst, then silence to the end. The
  // stretcher's own silence shortcut (above ~2x) used to let the first
  // burst's tail come back later; all the energy must sit at the two bursts.
  std::vector<float> src(4 * kRate, 0.f);
  const auto b1 = Burst(4 * kRate, kRate / 2, 2400);
  const auto b2 = Burst(4 * kRate, 3 * kRate / 2, 2400);
  for (size_t i = 0; i < src.size(); ++i) src[i] = b1[i] + b2[i];
  const std::string a = Buffer(src);
  for (double s : {0.5, 1.5, 2.0, 3.0, 4.0}) {
    Clip c = BufferClip("s", a, 0);
    c.speed = s;
    auto m = Compile(MonoPlan(c));
    const auto out = RenderAll(*m);
    const double c1 = (kRate / 2 + 1200.0) / s;
    const double c2 = (3 * kRate / 2 + 1200.0) / s;
    const double margin = 0.1 * kRate;  // 100 ms around each burst
    double total = 0;
    double outside = 0;
    for (int64_t i = 0; i < m->frames; ++i) {
      const double e = static_cast<double>(out[static_cast<size_t>(i)]) * out[static_cast<size_t>(i)];
      total += e;
      if (std::fabs(i - c1) > margin && std::fabs(i - c2) > margin) outside += e;
    }
    ASSERT_GT(total, 0.0);
    EXPECT_LT(outside / total, 0.01) << "speed " << s;
    // The second burst keeps its place (at 4x the stretcher weights the two
    // bursts unevenly, hence the wide bounds).
    double e2 = 0;
    for (int64_t i = static_cast<int64_t>(c2 - margin); i < static_cast<int64_t>(c2 + margin); ++i) {
      e2 += static_cast<double>(out[static_cast<size_t>(i)]) * out[static_cast<size_t>(i)];
    }
    EXPECT_GT(e2 / total, 0.25) << "speed " << s;
    EXPECT_LT(e2 / total, 0.85) << "speed " << s;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, PitchIsPreservedAtHalfAndDoubleSpeed) {
  const std::string a = Buffer(Sine(4 * kRate, 1000.0));
  for (double s : {0.5, 2.0, 1.25, 3.0}) {
    Clip c = BufferClip("s", a, 0);
    c.speed = s;
    auto m = Compile(MonoPlan(c));
    const auto out = RenderAll(*m);
    const double hz = PeakHz(out, m->frames / 2 - 8192);
    EXPECT_NEAR(hz, 1000.0, 10.0) << "speed " << s;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, KeepPitchFalseMovesThePitchWithTheSpeed) {
  const std::string a = Buffer(Sine(4 * kRate, 1000.0));
  for (double s : {0.5, 2.0, 1.5}) {
    Clip c = BufferClip("s", a, 0);
    c.speed = s;
    c.keepPitch = false;
    auto m = Compile(MonoPlan(c));
    const auto out = RenderAll(*m);
    const double hz = PeakHz(out, m->frames / 2 - 8192);
    EXPECT_NEAR(hz, 1000.0 * s, 10.0 * s) << "speed " << s;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, TransientsStayCompact) {
  // A 2 ms click-like burst: after stretching, most of its energy sits within
  // 40 ms of where it belongs (a smeared one would not), and none before it.
  const std::string a = Buffer(Burst(3 * kRate, 3 * kRate / 2, 96, 3000.0));
  for (double s : {0.5, 2.0}) {
    Clip c = BufferClip("s", a, 0);
    c.speed = s;
    auto m = Compile(MonoPlan(c));
    const auto out = RenderAll(*m);
    const int64_t at = static_cast<int64_t>((1.5 * kRate + 48) / s);
    double total = 0;
    double near = 0;
    double before = 0;
    for (int64_t i = 0; i < m->frames; ++i) {
      const double e = static_cast<double>(out[static_cast<size_t>(i)]) * out[static_cast<size_t>(i)];
      total += e;
      if (std::llabs(i - at) <= 1920) near += e;
      if (i < at - 1920) before += e;
    }
    ASSERT_GT(total, 0.0);
    EXPECT_GT(near / total, 0.80) << "speed " << s;
    EXPECT_LT(before / total, 0.10) << "speed " << s;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, FadesAndCrossfadesAreOnTheTimeline) {
  const std::string a = Buffer(std::vector<float>(4 * kRate, 0.5f));
  Clip c = BufferClip("s", a, 0);
  c.speed = 2.0;
  c.keepPitch = false;  // DC stays DC, so the gain shows exactly
  c.fadeIn = {500'000, FadeCurve::Linear};
  c.fadeOut = {500'000, FadeCurve::Linear};
  auto m = Compile(MonoPlan(c));
  ASSERT_EQ(m->frames, 2 * kRate);
  const auto out = RenderAll(*m);
  EXPECT_NEAR(out[12000], 0.25f, 0.01f);          // halfway up the fade-in
  EXPECT_NEAR(out[48000], 0.5f, 0.01f);           // full in the middle
  EXPECT_NEAR(out[2 * kRate - 12000], 0.25f, 0.01f);  // halfway down the fade-out

  // Two stretched clips that meet, crossfaded: the seam is where the timeline
  // puts it and the sum stays at the clips' level.
  Clip x = BufferClip("x", a, 0);
  x.speed = 2.0;
  x.keepPitch = false;
  x.sourceOutUs = 2'000'000;  // 1 s on the timeline
  Clip y = BufferClip("y", a, 1'000'000);
  y.speed = 2.0;
  y.keepPitch = false;
  y.sourceInUs = 1'000'000;
  y.sourceOutUs = 3'000'000;
  MixPlan p = MonoPlan(x);
  p.clips.push_back(y);
  p.crossfades = {Crossfade{0, 1, 200'000, FadeCurve::Linear}};
  auto cm = Compile(p);
  ASSERT_EQ(cm->frames, 2 * kRate);
  ASSERT_EQ(cm->crossfades.size(), 1u);
  EXPECT_EQ(cm->crossfades[0].startFrame, kRate - 4800);
  EXPECT_EQ(cm->crossfades[0].endFrame, kRate + 4800);
  const auto co = RenderAll(*cm);
  for (int64_t f = kRate - 4800; f < kRate + 4800; f += 97) {
    ASSERT_NEAR(co[static_cast<size_t>(f)], 0.5f, 0.01f) << f;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, ResampledClipFollowsTheSourceExactly) {
  // keepPitch false on a slow ramp is a plain read at speed s: frame t of the
  // timeline holds the ramp at `in + t · s`, with an offset in and a start.
  std::vector<float> ramp(4 * kRate);
  for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i) / ramp.size();
  const std::string a = Buffer(ramp);
  Clip c = BufferClip("s", a, 500'000);
  c.speed = 2.0;
  c.keepPitch = false;
  c.sourceInUs = 1'000'000;
  c.sourceOutUs = 3'000'000;
  auto m = Compile(MonoPlan(c));
  ASSERT_EQ(m->frames, 24000 + kRate);
  const auto out = RenderAll(*m);
  for (int64_t t = 2000; t < kRate - 2000; t += 331) {
    const double want = (kRate + 2.0 * t) / static_cast<double>(ramp.size());
    ASSERT_NEAR(out[static_cast<size_t>(24000 + t)], want, 2e-4) << t;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, SeekInsideAStretchedClipLandsOnTheRightSourcePosition) {
  // A burst at source 1.5 s, speed 0.5: it sits at 3.0 s. Seeking to 2.9 s
  // renders it 100 ms in, and the samples are those of an unbroken render.
  const std::string a = Buffer(Burst(2 * kRate, 3 * kRate / 2, 2400));
  Clip c = BufferClip("s", a, 0);
  c.speed = 0.5;
  auto m = Compile(MonoPlan(c));
  const auto ref = RenderAll(*m);
  MixEngine engine(kRate, 1);
  engine.Publish(m);
  std::vector<float> buf(4096);
  engine.Render(buf.data(), 480);
  const int64_t seekTo = static_cast<int64_t>(2.9 * kRate);
  engine.RequestSeek(seekTo);
  ASSERT_EQ(engine.Render(buf.data(), 4096), seekTo);
  EXPECT_EQ(std::memcmp(buf.data(), ref.data() + seekTo, buf.size() * sizeof(float)), 0);
  // The burst's centre (source 1.5 s + 1200 frames, at 0.5x) is 100 ms + 50 ms
  // after the seek point.
  const double centre = Centroid(ref, seekTo, m->frames);
  EXPECT_NEAR(centre, 2 * (1.5 * kRate + 1200.0), 48.0);
  // Seeking back before the clip's first frames also works.
  engine.RequestSeek(0);
  ASSERT_EQ(engine.Render(buf.data(), 4096), 0);
  EXPECT_EQ(std::memcmp(buf.data(), ref.data(), buf.size() * sizeof(float)), 0);
  pa_release_buffer(a);
}

TEST(AudioMixStretch, LiveSpeedChangeSwapsWithoutAClick) {
  const std::string a = Buffer(Sine(8 * kRate, 300.0, 0.8f));
  Clip c = BufferClip("s", a, 0);
  MixPlan pa = MonoPlan(c);
  MixPlan pb = pa;
  pb.clips[0].speed = 0.5;
  SourceStore store(kRate, 2, "");
  auto ca = PrepareMix(pa, &store, nullptr);
  auto cb = PrepareMix(pb, &store, nullptr);
  ASSERT_TRUE(ca.ok() && cb.ok());
  const auto ra = RenderAll(*ca.value);
  const auto rb = RenderAll(*cb.value);

  MixEngine engine(kRate, 1);
  engine.Publish(ca.value);
  std::vector<float> live(static_cast<size_t>(ca.value->frames));
  const int block = 480;
  const int64_t swapAt = 100 * block;
  for (int64_t pos = 0; pos < ca.value->frames; pos += block) {
    if (pos == swapAt) engine.Publish(cb.value);
    engine.Render(live.data() + pos, block);
  }
  const int fade = engine.swapFrames();
  for (int64_t f = 0; f < swapAt; ++f) ASSERT_EQ(live[f], ra[f]) << f;
  for (int64_t f = 0; f < fade; ++f) {
    const float w = static_cast<float>(f) / fade;
    const size_t i = static_cast<size_t>(swapAt + f);
    ASSERT_FLOAT_EQ(live[i], ra[i] + (rb[i] - ra[i]) * w) << f;
  }
  const int64_t end = std::min<int64_t>(ca.value->frames, cb.value->frames);
  for (int64_t f = swapAt + fade; f < end; ++f) ASSERT_EQ(live[f], rb[f]) << f;
  // The stretched clip is a different length: the new plan is half as fast.
  EXPECT_EQ(cb.value->frames, 2 * ca.value->frames);
  // No step beyond the sine's slope (a hard switch between unrelated phases
  // would jump by up to 1.6) across the swap.
  const double slope = 0.8 * 2 * kPi * 300.0 / kRate;
  for (int64_t f = swapAt - 2; f < swapAt + fade + 2; ++f) {
    ASSERT_LT(std::fabs(live[f + 1] - live[f]), slope * 2.0 + 1.6 / fade) << f;
  }
  pa_release_buffer(a);
}

TEST(AudioMixStretch, MixerUpdateStretchesOnlyAChangedClip) {
  const std::string a = Buffer(Sine(2 * kRate, 440.0));
  MixPlan p;
  p.channels = 1;
  Clip slow = BufferClip("slow", a, 0);
  slow.speed = 0.5;
  Clip fast = BufferClip("fast", a, 0);
  fast.speed = 2.0;
  p.clips = {slow, fast};
  auto created = AudioMixer::Create(p, "", nullptr);
  ASSERT_TRUE(created.ok()) << created.status.errorMessage;
  auto mixer = created.value;
  const SourceData* slowBefore = mixer->plan()->clips[0].source.get();
  const SourceData* fastBefore = mixer->plan()->clips[1].source.get();
  ASSERT_NE(slowBefore, nullptr);
  p.clips[0].gain = 0.5;  // not a speed change: the stretched source is reused
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  EXPECT_EQ(mixer->plan()->clips[0].source.get(), slowBefore);
  EXPECT_EQ(mixer->plan()->clips[1].source.get(), fastBefore);
  p.clips[1].speed = 1.5;  // only this clip is stretched again
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  EXPECT_EQ(mixer->plan()->clips[0].source.get(), slowBefore);
  EXPECT_NE(mixer->plan()->clips[1].source.get(), fastBefore);
  EXPECT_EQ(mixer->plan()->clips[1].end - mixer->plan()->clips[1].start, 64000);
  p.clips[1].speed = 1.0;  // back to the plain source
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  EXPECT_EQ(mixer->plan()->clips[1].end - mixer->plan()->clips[1].start, 2 * kRate);
  pa_release_buffer(a);
}

TEST(AudioMixStretch, BlockSplitInvarianceAndStereoHoldForAStretchedMix) {
  std::vector<float> st(2 * kRate * 2);
  for (int64_t i = 0; i < 2 * kRate; ++i) {
    st[static_cast<size_t>(2 * i)] = 0.4f * static_cast<float>(std::sin(2 * kPi * 440.0 * i / kRate));
    st[static_cast<size_t>(2 * i + 1)] = 0.4f * static_cast<float>(std::sin(2 * kPi * 660.0 * i / kRate));
  }
  const std::string a = Buffer(st, kRate, 2);
  Clip c = BufferClip("s", a, 0);
  c.speed = 0.75;
  MixPlan p;
  p.channels = 2;
  p.clips = {c};
  auto m = Compile(p);
  ASSERT_EQ(m->channels, 2);
  const auto whole = RenderAll(*m);
  std::vector<float> parts(whole.size());
  for (int64_t pos = 0; pos < m->frames; pos += 333) {
    const int n = static_cast<int>(std::min<int64_t>(333, m->frames - pos));
    RenderMix(*m, pos, n, parts.data() + pos * 2);
  }
  EXPECT_EQ(std::memcmp(whole.data(), parts.data(), whole.size() * sizeof(float)), 0);
  // The two channels keep their own pitch.
  std::vector<float> l(whole.size() / 2);
  std::vector<float> r(whole.size() / 2);
  for (size_t i = 0; i < l.size(); ++i) {
    l[i] = whole[2 * i];
    r[i] = whole[2 * i + 1];
  }
  EXPECT_NEAR(PeakHz(l, static_cast<int64_t>(l.size() / 2) - 8192), 440.0, 10.0);
  EXPECT_NEAR(PeakHz(r, static_cast<int64_t>(r.size() / 2) - 8192), 660.0, 10.0);
  pa_release_buffer(a);
}

TEST(AudioMixStretch, ALongClipIsSpooledAndStillExact) {
  // 40 s at 0.5x is 80 s of output: above the RAM limit, it goes straight to a
  // memory-mapped spool file as it is produced.
  const std::string a = Buffer(Sine(40 * kRate, 700.0));
  Clip c = BufferClip("s", a, 0);
  c.speed = 0.5;
  auto created = AudioMixer::Create(MonoPlan(c), ::testing::TempDir(), nullptr);
  ASSERT_TRUE(created.ok()) << created.status.errorMessage;
  const CompiledPtr m = created.value->plan();
  ASSERT_EQ(m->frames, 80 * kRate);
  size_t ram = 0, mapped = 0;
  created.value->Memory(&ram, &mapped);
  EXPECT_EQ(ram, 0u);
  EXPECT_EQ(mapped, static_cast<size_t>(80) * kRate * sizeof(float));
  std::vector<float> out(48000);
  RenderMix(*m, 40 * kRate, 48000, out.data());
  std::vector<float> x(16384 * 2, 0.f);
  RenderMix(*m, 40 * kRate - 8192, 16384, x.data());
  EXPECT_NEAR(PeakHz(x, 0), 700.0, 10.0);
  RenderMix(*m, m->frames - 100, 100, out.data());  // the very end is there
  double e = 0;
  for (int i = 0; i < 100; ++i) e += std::fabs(out[static_cast<size_t>(i)]);
  EXPECT_GT(e / 100, 0.05);
  pa_release_buffer(a);
}
