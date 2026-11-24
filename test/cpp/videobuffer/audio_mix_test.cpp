// Native mixer (E21 / E10): plan wire format, per-frame gains, pan law,
// fades, automation, mutes, crossfades, ducking, block-split invariance and
// live plan swaps. Pure mixing, no FFmpeg (sources are AudioBuffers at the
// mix rate).

#include "AudioRegistry.h"
#include "mix/AudioMixer.h"
#include "mix/MixEngine.h"
#include "mix/MixPlan.h"
#include "mix/MixRender.h"
#include "mix/MixSource.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <random>
#include <string>
#include <thread>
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

std::vector<float> Dc(int64_t frames, float v = 1.f, int channels = 1) {
  return std::vector<float>(static_cast<size_t>(frames * channels), v);
}

std::vector<float> Sine(int64_t frames, double hz, float amp = 0.5f, int rate = kRate) {
  std::vector<float> v(static_cast<size_t>(frames));
  for (int64_t i = 0; i < frames; ++i) {
    v[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2 * kPi * hz * i / rate));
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

int64_t Us(int64_t frames) { return frames * 1000000 / kRate; }

}  // namespace

// --------------------------------------------------------------------------
// Plan wire format and validation

TEST(AudioMixPlan, WireRoundTripKeepsEveryField) {
  MixPlan p;
  p.sampleRate = 44100;
  p.channels = 2;
  p.durationUs = 9'000'000;
  Clip a = BufferClip("music", "off_a", 0);
  a.sourceInUs = 250'000;
  a.sourceOutUs = 4'000'000;
  a.gain = 0.75;
  a.pan = -0.25;
  a.fadeIn = {120'000, FadeCurve::SCurve};
  a.fadeOut = {300'000, FadeCurve::Exponential};
  a.gainPoints = {{0, 1.0}, {1'000'000, 0.5}};
  a.muteRanges = {{2'000'000, 2'500'000}};
  Clip b = BufferClip("voice", "off_b", 3'750'000);
  b.source.kind = SourceKind::Video;
  p.clips = {a, b};
  p.ducking = {Ducking{{0}, {1}, -9.0, 30.0, 400.0}};
  p.crossfades = {Crossfade{0, 1, 200'000, FadeCurve::Linear}};
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(p, &nums, &strs);
  MixPlan q;
  auto st = DecodeMixPlanWire(nums, strs, &q);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(q.sampleRate, 44100);
  EXPECT_EQ(q.durationUs, 9'000'000);
  ASSERT_EQ(q.clips.size(), 2u);
  EXPECT_EQ(q.clips[0].id, "music");
  EXPECT_EQ(q.clips[0].source.ref, "off_a");
  EXPECT_EQ(q.clips[1].source.kind, SourceKind::Video);
  EXPECT_EQ(q.clips[0].sourceInUs, 250'000);
  EXPECT_EQ(q.clips[0].sourceOutUs, 4'000'000);
  EXPECT_EQ(q.clips[0].fadeIn.curve, FadeCurve::SCurve);
  EXPECT_EQ(q.clips[0].fadeOut.durationUs, 300'000);
  EXPECT_EQ(q.clips[0].fadeOut.curve, FadeCurve::Exponential);
  EXPECT_EQ(q.clips[0].fadeIn.durationUs, 120'000);
  EXPECT_DOUBLE_EQ(q.clips[0].gain, 0.75);
  EXPECT_EQ(q.clips[1].startUs, 3'750'000);
  EXPECT_DOUBLE_EQ(q.ducking[0].amountDb, -9.0);
  EXPECT_DOUBLE_EQ(q.ducking[0].attackMs, 30.0);
  EXPECT_EQ(q.ducking[0].targets, std::vector<int>{0});
  EXPECT_EQ(q.crossfades[0].durationUs, 200'000);
  EXPECT_EQ(q.crossfades[0].from, 0);
  EXPECT_EQ(q.crossfades[0].to, 1);
  EXPECT_DOUBLE_EQ(q.clips[0].pan, -0.25);
  ASSERT_EQ(q.clips[0].gainPoints.size(), 2u);
  EXPECT_DOUBLE_EQ(q.clips[0].gainPoints[1].gain, 0.5);
  ASSERT_EQ(q.clips[0].muteRanges.size(), 1u);
  EXPECT_EQ(q.clips[0].muteRanges[0].toUs, 2'500'000);
  ASSERT_EQ(q.ducking.size(), 1u);
  EXPECT_EQ(q.ducking[0].triggers, std::vector<int>{1});
  EXPECT_DOUBLE_EQ(q.ducking[0].releaseMs, 400.0);
  ASSERT_EQ(q.crossfades.size(), 1u);
  EXPECT_EQ(q.crossfades[0].curve, FadeCurve::Linear);
}

TEST(AudioMixPlan, RejectsMalformedPlansAndSpeedUntilStretchExists) {
  MixPlan p;
  p.clips = {BufferClip("a", "off_a", 0)};
  std::vector<double> nums;
  std::vector<std::string> strs;
  EncodeMixPlanWire(p, &nums, &strs);
  MixPlan q;
  auto truncated = nums;
  truncated.pop_back();
  EXPECT_EQ(DecodeMixPlanWire(truncated, strs, &q).errorCode, kErrMixInvalidPlan);
  auto badVersion = nums;
  badVersion[0] = 7;
  EXPECT_EQ(DecodeMixPlanWire(badVersion, strs, &q).errorCode, kErrMixInvalidPlan);

  MixPlan s = p;
  s.clips[0].speed = 0.5;
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixUnsupported);
  s = p;
  s.clips[0].keepPitch = false;
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixUnsupported);
  s = p;
  s.channels = 3;
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan);
  s = p;
  s.clips[0].pan = 1.5;
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan);
  s = p;
  s.clips[0].sourceOutUs = 0;
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan);
  s = p;
  s.clips.push_back(BufferClip("a", "off_b", 0));
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan) << "duplicate id";
  s = p;
  s.ducking = {Ducking{{0}, {0}, -6, 10, 10}};
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan) << "ducks itself";
  s = p;
  s.clips[0].gainPoints = {{10, 1.0}, {5, 1.0}};
  EXPECT_EQ(ValidateMixPlan(s).errorCode, kErrMixInvalidPlan) << "out of order";
}

// --------------------------------------------------------------------------
// Levels and goldens

TEST(AudioMixRender, MonoOnStereoIsCentredAtMinusThreeDecibels) {
  const std::string id = Buffer(Dc(480, 0.8f));
  MixPlan p;
  p.clips = {BufferClip("v", id, 0)};
  auto m = Compile(p);
  const auto out = RenderAll(*m);
  const float want = static_cast<float>(0.8 * std::cos(kPi / 4));  // −3.01 dB
  for (int i = 0; i < 480; ++i) {
    ASSERT_FLOAT_EQ(out[i * 2], want) << i;
    ASSERT_FLOAT_EQ(out[i * 2 + 1], want) << i;
  }
  // Power is kept: L² + R² equals the mono power.
  EXPECT_NEAR(out[0] * out[0] + out[1] * out[1], 0.64, 1e-6);
  EXPECT_NEAR(20 * std::log10(want / 0.8), -3.0103, 1e-3);

  p.clips[0].pan = -1;
  auto left = RenderAll(*Compile(p));
  EXPECT_FLOAT_EQ(left[0], 0.8f);
  EXPECT_NEAR(left[1], 0.f, 1e-7);
  p.clips[0].pan = 1;
  auto right = RenderAll(*Compile(p));
  EXPECT_NEAR(right[0], 0.f, 1e-7);
  EXPECT_FLOAT_EQ(right[1], 0.8f);
  pa_release_buffer(id);
}

TEST(AudioMixRender, StereoPassesUnchangedAndBalances) {
  std::vector<float> lr;
  for (int i = 0; i < 480; ++i) {
    lr.push_back(0.25f + i * 1e-4f);
    lr.push_back(-0.5f + i * 1e-4f);
  }
  const std::string id = Buffer(lr, kRate, 2);
  MixPlan p;
  p.clips = {BufferClip("m", id, 0)};
  const auto out = RenderAll(*Compile(p));
  ASSERT_EQ(out.size(), lr.size());
  EXPECT_EQ(std::memcmp(out.data(), lr.data(), lr.size() * sizeof(float)), 0)
      << "a centred stereo clip is bit-exact";
  p.clips[0].pan = -0.5;
  const auto bal = RenderAll(*Compile(p));
  EXPECT_FLOAT_EQ(bal[0], lr[0]);
  EXPECT_FLOAT_EQ(bal[1], lr[1] * 0.5f);
  // Stereo on a mono mix: the channels averaged.
  p.channels = 1;
  p.clips[0].pan = 0;
  const auto mono = RenderAll(*Compile(p));
  EXPECT_FLOAT_EQ(mono[10], 0.5f * (lr[20] + lr[21]));
  pa_release_buffer(id);
}

TEST(AudioMixRender, SampleExactGoldenAgainstAReferenceMix) {
  // Two overlapping clips with every per-clip control, compared frame by
  // frame with a direct evaluation of the documented formulas.
  const int64_t n = 9600;  // 200 ms
  const auto a = Sine(n, 440.0, 0.5f);
  const auto b = Sine(n, 660.0, 0.4f);
  const std::string ida = Buffer(a);
  const std::string idb = Buffer(b);
  MixPlan p;
  p.durationUs = Us(12000);
  Clip ca = BufferClip("a", ida, 0);
  ca.gain = 0.9;
  ca.pan = -0.3;
  ca.fadeIn = {Us(960), FadeCurve::EqualPower};
  ca.fadeOut = {Us(1440), FadeCurve::Linear};
  ca.gainPoints = {{Us(2400), 1.0}, {Us(4800), 0.25}};
  ca.muteRanges = {{Us(6000), Us(6600)}};
  Clip cb = BufferClip("b", idb, Us(2400));
  cb.sourceInUs = Us(480);
  cb.pan = 0.6;
  cb.fadeIn = {Us(480), FadeCurve::SCurve};
  cb.fadeOut = {Us(2400), FadeCurve::Exponential};
  p.clips = {ca, cb};
  auto m = Compile(p);
  ASSERT_EQ(m->frames, 12000);
  const auto out = RenderAll(*m);

  const int64_t ramp = 240;  // 5 ms
  auto curve = [](int kind, double t) {
    if (t <= 0) return 0.0;
    if (t >= 1) return 1.0;
    switch (kind) {
      case 0: return t;
      case 1: return std::sin(t * kPi / 2);
      case 2: return t * t * (3 - 2 * t);
      default: return std::pow(10.0, 3.0 * (t - 1));
    }
  };
  auto refA = [&](int64_t f, double* l, double* r) {
    *l = *r = 0;
    if (f < 0 || f >= n) return;
    double g = 0.9;
    if (f < 960) g *= curve(1, f / 960.0);
    if (f >= n - 1440) g *= curve(0, (n - f) / 1440.0);
    if (f <= 2400) g *= 1.0;
    else if (f >= 4800) g *= 0.25;
    else g *= 1.0 + (0.25 - 1.0) * (f - 2400) / 2400.0;
    if (f >= 6000 && f < 6600) g = 0;
    else if (f >= 6000 - ramp && f < 6000) g *= (6000 - f) / static_cast<double>(ramp);
    else if (f >= 6600 && f < 6600 + ramp) g *= (f - 6600 + 1) / static_cast<double>(ramp);
    const double th = (-0.3 + 1) * kPi / 4;
    *l = a[static_cast<size_t>(f)] * std::cos(th) * g;
    *r = a[static_cast<size_t>(f)] * std::sin(th) * g;
  };
  auto refB = [&](int64_t f, double* l, double* r) {
    *l = *r = 0;
    const int64_t start = 2400;
    const int64_t len = n - 480;
    if (f < start || f >= start + len) return;
    const int64_t k = f - start;
    double g = 1.0;
    if (k < 480) g *= curve(2, k / 480.0);
    if (k >= len - 2400) g *= curve(3, (len - k) / 2400.0);
    const double th = (0.6 + 1) * kPi / 4;
    const double s = b[static_cast<size_t>(480 + k)];
    *l = s * std::cos(th) * g;
    *r = s * std::sin(th) * g;
  };
  double maxErr = 0;
  for (int64_t f = 0; f < m->frames; ++f) {
    double al, ar, bl, br;
    refA(f, &al, &ar);
    refB(f, &bl, &br);
    maxErr = std::max({maxErr, std::fabs(out[f * 2] - (al + bl)),
                       std::fabs(out[f * 2 + 1] - (ar + br))});
  }
  EXPECT_LT(maxErr, 2e-7) << "within float rounding of the reference";
  pa_release_buffer(ida);
  pa_release_buffer(idb);
}

TEST(AudioMixRender, FadeCurvesHaveTheirDocumentedShape) {
  const std::string id = Buffer(Dc(4800));
  for (FadeCurve c : {FadeCurve::Linear, FadeCurve::EqualPower, FadeCurve::SCurve,
                      FadeCurve::Exponential}) {
    MixPlan p;
    p.channels = 1;
    Clip k = BufferClip("x", id, 0);
    k.fadeIn = {Us(1000), c};
    k.fadeOut = {Us(1000), c};
    p.clips = {k};
    const auto out = RenderAll(*Compile(p));
    EXPECT_EQ(out[0], 0.f) << "fade-in starts silent";
    EXPECT_FLOAT_EQ(out[500], static_cast<float>(CurveValue(c, 0.5)));
    EXPECT_FLOAT_EQ(out[2000], 1.f);
    EXPECT_FLOAT_EQ(out[4800 - 500], static_cast<float>(CurveValue(c, 0.5)))
        << "fade-out mirrors the fade-in";
    EXPECT_FLOAT_EQ(out[4799], static_cast<float>(CurveValue(c, 1.0 / 1000)));
  }
  EXPECT_DOUBLE_EQ(CurveValue(FadeCurve::Linear, 0.25), 0.25);
  EXPECT_NEAR(CurveValue(FadeCurve::EqualPower, 0.5), std::sqrt(0.5), 1e-12);
  EXPECT_DOUBLE_EQ(CurveValue(FadeCurve::SCurve, 0.5), 0.5);
  EXPECT_NEAR(20 * std::log10(CurveValue(FadeCurve::Exponential, 0.5)), -30.0, 1e-9);
  pa_release_buffer(id);
}

TEST(AudioMixRender, GainPointsInterpolateAndHold) {
  const std::string id = Buffer(Dc(4800));
  MixPlan p;
  p.channels = 1;
  Clip k = BufferClip("x", id, Us(480));
  k.gainPoints = {{Us(1000), 0.2}, {Us(2000), 1.0}, {Us(3000), 0.0}};
  p.clips = {k};
  const auto out = RenderAll(*Compile(p));
  EXPECT_FLOAT_EQ(out[480 + 0], 0.2f) << "first value holds before the first point";
  EXPECT_FLOAT_EQ(out[480 + 1000], 0.2f);
  EXPECT_FLOAT_EQ(out[480 + 1500], 0.6f);
  EXPECT_FLOAT_EQ(out[480 + 2000], 1.0f);
  EXPECT_FLOAT_EQ(out[480 + 2250], 0.75f);
  EXPECT_EQ(out[480 + 3000], 0.f);
  EXPECT_EQ(out[480 + 4000], 0.f) << "last value holds";
  pa_release_buffer(id);
}

TEST(AudioMixRender, MuteRangeIsSilentWithShortRamps) {
  const std::string id = Buffer(Dc(9600));
  MixPlan p;
  p.channels = 1;
  Clip k = BufferClip("x", id, 0);
  k.muteRanges = {{Us(4800), Us(7200)}};
  p.clips = {k};
  const auto out = RenderAll(*Compile(p));
  for (int f = 4800; f < 7200; ++f) ASSERT_EQ(out[f], 0.f) << f;
  EXPECT_FLOAT_EQ(out[4800 - 240 - 1], 1.f) << "untouched before the ramp";
  EXPECT_FLOAT_EQ(out[4800 - 120], 0.5f) << "linear 5 ms ramp down";
  EXPECT_FLOAT_EQ(out[7200 + 119], 0.5f) << "and up again";
  EXPECT_FLOAT_EQ(out[7200 + 240], 1.f);
  pa_release_buffer(id);
}

// --------------------------------------------------------------------------
// Crossfades

TEST(AudioMixCrossfade, EqualPowerAtTheSeamUsingTheHandles) {
  // A on the left, B on the right (pan ±1 puts each on one channel at unity),
  // so the channels are the two crossfade gains.
  const std::string id = Buffer(Dc(48000));
  MixPlan p;
  Clip a = BufferClip("a", id, 0);
  a.sourceInUs = 0;
  a.sourceOutUs = 500'000;
  a.pan = -1;
  Clip b = BufferClip("b", id, 500'000);
  b.sourceInUs = 300'000;  // 300 ms of material before its in
  b.sourceOutUs = 900'000;
  b.pan = 1;
  p.clips = {a, b};
  p.crossfades = {Crossfade{0, 1, 100'000, FadeCurve::EqualPower}};
  auto m = Compile(p);
  ASSERT_EQ(m->crossfades.size(), 1u);
  EXPECT_EQ(m->crossfades[0].startFrame, 24000 - 2400) << "centred on the seam";
  EXPECT_EQ(m->crossfades[0].endFrame, 24000 + 2400);
  const auto out = RenderAll(*m);
  for (int64_t f = 21600; f < 26400; ++f) {
    const double ga = out[f * 2];
    const double gb = out[f * 2 + 1];
    ASSERT_NEAR(ga * ga + gb * gb, 1.0, 2e-6) << "constant power at " << f;
  }
  EXPECT_FLOAT_EQ(out[21599 * 2], 1.f) << "A at full before";
  EXPECT_NEAR(out[21599 * 2 + 1], 0.f, 1e-7) << "B silent before";
  EXPECT_NEAR(out[26400 * 2], 0.f, 1e-7) << "A silent after";
  EXPECT_FLOAT_EQ(out[26400 * 2 + 1], 1.f);
  EXPECT_NEAR(out[24000 * 2], std::sqrt(0.5), 1e-6) << "−3 dB each at the centre";

  // Linear: constant gain instead of constant power.
  p.crossfades[0].curve = FadeCurve::Linear;
  const auto lin = RenderAll(*Compile(p));
  for (int64_t f = 21600; f < 26400; ++f) {
    ASSERT_NEAR(lin[f * 2] + lin[f * 2 + 1], 1.0, 2e-6) << f;
  }
  pa_release_buffer(id);
}

TEST(AudioMixCrossfade, ShortensToTheMaterialThereIsAndRejectsAGap) {
  const std::string id = Buffer(Dc(48000));
  MixPlan p;
  Clip a = BufferClip("a", id, 0);
  a.sourceOutUs = 500'000;
  Clip b = BufferClip("b", id, 500'000);
  b.sourceInUs = 0;  // nothing before its in: the fade runs after the seam
  b.sourceOutUs = 400'000;
  p.clips = {a, b};
  p.crossfades = {Crossfade{0, 1, 100'000, FadeCurve::EqualPower}};
  auto m = Compile(p);
  EXPECT_EQ(m->crossfades[0].startFrame, 24000);
  EXPECT_EQ(m->crossfades[0].endFrame, 24000 + 4800);

  b.startUs = 510'000;  // 10 ms gap
  p.clips = {a, b};
  SourceStore store(kRate, 2, "");
  auto r = PrepareMix(p, &store, nullptr);
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(r.status.errorCode, kErrMixInvalidPlan);
  pa_release_buffer(id);
}

// --------------------------------------------------------------------------
// Ducking

TEST(AudioMixDucking, EnvelopeRampsInDecibelsOverAttackAndRelease) {
  const std::string music = Buffer(Dc(4 * kRate));
  const std::string speech = Buffer(Dc(kRate / 2, 0.f));
  MixPlan p;
  p.channels = 1;
  Clip m = BufferClip("music", music, 0);
  Clip s1 = BufferClip("speech", speech, 1'000'000);
  s1.sourceOutUs = 500'000;  // speech at [1.0, 1.5) s
  Clip s2 = BufferClip("speech2", speech, 1'600'000);
  s2.sourceOutUs = 500'000;  // and [1.6, 2.1) s
  p.clips = {m, s1, s2};
  p.ducking = {Ducking{{0}, {1, 2}, -12.0, 100.0, 200.0}};
  auto c = Compile(p);
  const auto out = RenderAll(*c);
  auto db = [&](double sec) {
    return 20 * std::log10(out[static_cast<size_t>(std::llround(sec * kRate))]);
  };
  EXPECT_NEAR(db(0.9), 0.0, 1e-6) << "full before the speech";
  EXPECT_NEAR(db(1.05), -6.0, 1e-3) << "half way through the attack";
  EXPECT_NEAR(db(1.1), -12.0, 1e-3) << "fully ducked after the attack";
  EXPECT_NEAR(db(1.4), -12.0, 1e-3);
  EXPECT_NEAR(db(1.55), -9.0, 1e-3) << "releasing (a quarter of the way)";
  // The next trigger starts at depth 0.5 and needs half an attack to get back.
  EXPECT_NEAR(db(1.6), -6.0, 1e-3);
  EXPECT_NEAR(db(1.65), -12.0, 1e-3);
  EXPECT_NEAR(db(2.2), -6.0, 1e-3) << "half way through the release";
  EXPECT_NEAR(db(2.3), 0.0, 1e-6) << "back to full";
  pa_release_buffer(music);
  pa_release_buffer(speech);
}

// --------------------------------------------------------------------------
// Live rendering

namespace {

MixPlan BusyPlan(const std::string& a, const std::string& b, double gainB = 1.0) {
  MixPlan p;
  Clip ca = BufferClip("a", a, 0);
  ca.fadeIn = {50'000, FadeCurve::EqualPower};
  ca.gainPoints = {{100'000, 1.0}, {400'000, 0.3}};
  ca.muteRanges = {{600'000, 650'000}};
  Clip cb = BufferClip("b", b, 250'000);
  cb.pan = 0.4;
  cb.gain = gainB;
  cb.fadeOut = {100'000, FadeCurve::SCurve};
  p.clips = {ca, cb};
  p.ducking = {Ducking{{0}, {1}, -8.0, 20.0, 80.0}};
  return p;
}

}  // namespace

TEST(AudioMixLive, AnySplitIntoBlocksGivesTheSameSamples) {
  const std::string a = Buffer(Sine(kRate, 220.0));
  const std::string b = Buffer(Sine(kRate / 2, 990.0));
  auto m = Compile(BusyPlan(a, b));
  const auto whole = RenderAll(*m);
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> len(1, 2000);
  std::vector<float> split(whole.size());
  for (int64_t pos = 0; pos < m->frames;) {
    const int n = static_cast<int>(std::min<int64_t>(len(rng), m->frames - pos));
    RenderMix(*m, pos, n, split.data() + pos * 2);
    pos += n;
  }
  EXPECT_EQ(std::memcmp(whole.data(), split.data(), whole.size() * sizeof(float)), 0);

  // The engine's playhead renders exactly the offline mix.
  MixEngine engine(kRate, 2);
  engine.Publish(m);
  std::vector<float> live(whole.size());
  for (int64_t pos = 0; pos < m->frames;) {
    const int n = static_cast<int>(std::min<int64_t>(480, m->frames - pos));
    EXPECT_EQ(engine.Render(live.data() + pos * 2, n), pos);
    pos += n;
  }
  EXPECT_EQ(std::memcmp(whole.data(), live.data(), whole.size() * sizeof(float)), 0);
  pa_release_buffer(a);
  pa_release_buffer(b);
}

TEST(AudioMixLive, PlanSwapCrossfadesWithoutAJump) {
  const std::string a = Buffer(Sine(2 * kRate, 300.0, 0.8f));
  MixPlan pa;
  pa.channels = 1;
  pa.clips = {BufferClip("s", a, 0)};
  MixPlan pb = pa;
  pb.clips[0].gain = 0.1;
  auto ma = Compile(pa);
  auto mb = Compile(pb);
  const auto ra = RenderAll(*ma);
  const auto rb = RenderAll(*mb);

  MixEngine engine(kRate, 1);
  engine.Publish(ma);
  std::vector<float> live(static_cast<size_t>(ma->frames));
  const int block = 480;
  const int64_t swapAt = 20 * block + 0;
  for (int64_t pos = 0; pos < ma->frames; pos += block) {
    if (pos == swapAt) engine.Publish(mb);
    engine.Render(live.data() + pos, block);
  }
  const int fade = engine.swapFrames();
  ASSERT_EQ(fade, 480);
  for (int64_t f = 0; f < swapAt; ++f) ASSERT_EQ(live[f], ra[f]) << f;
  for (int64_t f = 0; f < fade; ++f) {
    const float w = static_cast<float>(f) / fade;
    const size_t i = static_cast<size_t>(swapAt + f);
    ASSERT_FLOAT_EQ(live[i], ra[i] + (rb[i] - ra[i]) * w) << f;
  }
  for (int64_t f = swapAt + fade; f < ma->frames; ++f) ASSERT_EQ(live[f], rb[f]) << f;
  // No step bigger than the sine's own slope (a hard switch jumps ~0.7).
  const double slope = 0.8 * 2 * kPi * 300.0 / kRate;
  for (int64_t f = swapAt - 2; f < swapAt + fade + 2; ++f) {
    ASSERT_LT(std::fabs(live[f + 1] - live[f]), slope * 1.05 + 0.8 * 0.9 / fade) << f;
  }
  EXPECT_EQ(engine.swaps(), 2u);
  pa_release_buffer(a);
}

TEST(AudioMixLive, SeekRestartsAtTheFrameWithoutAFade) {
  const std::string a = Buffer(Sine(kRate, 500.0));
  MixPlan p;
  p.clips = {BufferClip("s", a, 0)};
  auto m = Compile(p);
  const auto ref = RenderAll(*m);
  MixEngine engine(kRate, 2);
  engine.Publish(m);
  std::vector<float> buf(960);
  engine.Render(buf.data(), 480);
  engine.RequestSeek(24000);
  EXPECT_EQ(engine.Render(buf.data(), 480), 24000);
  EXPECT_EQ(std::memcmp(buf.data(), ref.data() + 24000 * 2, 960 * sizeof(float)), 0);
  pa_release_buffer(a);
}

TEST(AudioMixLive, PublishingWhileRenderingIsSafe) {
  const std::string a = Buffer(Sine(kRate, 500.0));
  MixPlan p;
  p.clips = {BufferClip("s", a, 0)};
  std::vector<CompiledPtr> plans;
  for (int i = 0; i < 8; ++i) {
    p.clips[0].gain = 0.1 * (i + 1);
    plans.push_back(Compile(p));
  }
  MixEngine engine(kRate, 2);
  engine.Publish(plans[0]);
  std::atomic<bool> stop{false};
  std::atomic<int> blocks{0};
  std::thread render([&] {
    std::vector<float> buf(480 * 2);
    while (!stop.load()) {
      engine.Render(buf.data(), 480);
      blocks.fetch_add(1);
      if (engine.cursor() > 40000) engine.RequestSeek(0);
    }
  });
  // Publish for as long as it takes the render thread to run (a loaded machine can start
  // it late): at least 2000 publishes, and until it has rendered 200 blocks.
  const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  for (int i = 0;
       (i < 2000 || blocks.load() < 200) && std::chrono::steady_clock::now() < giveUp; ++i) {
    engine.Publish(plans[static_cast<size_t>(i % 8)]);
    if (i >= 2000) std::this_thread::yield();
  }
  stop.store(true);
  render.join();
  engine.Collect();
  EXPECT_GE(blocks.load(), 200) << "the render thread never ran";
  EXPECT_GT(engine.swaps(), 0u);
  pa_release_buffer(a);
}

TEST(AudioMixLive, MixerUpdateKeepsSourcesAndRejectsAFormatChange) {
  const std::string a = Buffer(Sine(kRate, 500.0));
  MixPlan p;
  p.clips = {BufferClip("s", a, 0)};
  auto created = AudioMixer::Create(p, "", nullptr);
  ASSERT_TRUE(created.ok()) << created.status.errorMessage;
  auto mixer = created.value;
  const SourceData* before = mixer->plan()->clips[0].source.get();
  p.clips[0].gain = 0.5;
  ASSERT_TRUE(mixer->Update(p, nullptr).ok);
  EXPECT_EQ(mixer->plan()->clips[0].source.get(), before) << "the source is reused";
  MixPlan other = p;
  other.channels = 1;
  EXPECT_EQ(mixer->Update(other, nullptr).errorCode, kErrMixInvalidPlan);
  size_t ram = 1, mapped = 1;
  mixer->Memory(&ram, &mapped);
  EXPECT_EQ(ram, 0u) << "a buffer at the mix rate is read in place";
  EXPECT_EQ(mapped, 0u);
  pa_release_buffer(a);
}
