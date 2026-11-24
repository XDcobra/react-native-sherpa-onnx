#include "mix/MixRender.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

constexpr double kHalfPi = 1.57079632679489661923;

std::string Name(const MixPlan& plan, int i) {
  const std::string& id = plan.clips[static_cast<size_t>(i)].id;
  return id.empty() ? "clip " + std::to_string(i) : "clip '" + id + "'";
}

/** Piecewise-linear value at `n`; holds the first / last value outside. */
double EnvAt(const std::vector<EnvPoint>& pts, double n, size_t* cursor) {
  if (pts.empty()) return 1.0;
  if (n <= pts.front().frame) return pts.front().value;
  if (n >= pts.back().frame) return pts.back().value;
  size_t k = *cursor;
  if (k >= pts.size() || pts[k].frame > n) k = 0;
  while (k + 1 < pts.size() && pts[k + 1].frame <= n) ++k;
  *cursor = k;
  const EnvPoint& a = pts[k];
  const EnvPoint& b = pts[k + 1];
  if (b.frame <= a.frame) return b.value;
  return a.value + (b.value - a.value) * (n - a.frame) / (b.frame - a.frame);
}

void MergeIntervals(std::vector<std::pair<int64_t, int64_t>>* v) {
  std::sort(v->begin(), v->end());
  std::vector<std::pair<int64_t, int64_t>> out;
  for (const auto& iv : *v) {
    if (iv.second <= iv.first) continue;
    if (!out.empty() && iv.first <= out.back().second) {
      out.back().second = std::max(out.back().second, iv.second);
    } else {
      out.push_back(iv);
    }
  }
  *v = std::move(out);
}

/**
 * Depth 0..1 of a duck that follows the key intervals: rises at 1/attack
 * per frame while a trigger plays, falls at 1/release per frame otherwise
 * (instant when the time is 0).
 */
std::vector<EnvPoint> DuckDepth(const std::vector<std::pair<int64_t, int64_t>>& keys,
                                double attack, double release) {
  std::vector<EnvPoint> pts;
  double lastFrame = 0;
  double lastValue = 0;
  bool any = false;
  for (const auto& iv : keys) {
    const double s = static_cast<double>(iv.first);
    const double e = static_cast<double>(iv.second);
    double v = 0;
    if (any) {
      // Release from the previous interval up to this one.
      const double reach = release > 0 ? lastFrame + lastValue * release : lastFrame;
      if (reach <= s) {
        if (reach > lastFrame) pts.push_back({reach, 0.0});
        else pts.push_back({lastFrame, 0.0});
        v = 0;
      } else {
        v = lastValue - (s - lastFrame) / release;
      }
    }
    pts.push_back({s, v});
    // Attack.
    double top = e;
    double topValue;
    if (attack <= 0) {
      pts.push_back({s, 1.0});
      topValue = 1.0;
    } else {
      const double full = s + (1.0 - v) * attack;
      if (full < e) {
        pts.push_back({full, 1.0});
        topValue = 1.0;
      } else {
        topValue = v + (e - s) / attack;
      }
    }
    pts.push_back({top, topValue});
    lastFrame = e;
    lastValue = topValue;
    any = true;
  }
  if (any) {
    const double reach = release > 0 ? lastFrame + lastValue * release : lastFrame;
    pts.push_back({reach, 0.0});
  }
  return pts;
}

}  // namespace

double CurveValue(FadeCurve curve, double t) {
  if (t <= 0) return 0.0;
  if (t >= 1) return 1.0;
  switch (curve) {
    case FadeCurve::Linear:
      return t;
    case FadeCurve::EqualPower:
      return std::sin(t * kHalfPi);
    case FadeCurve::SCurve:
      return t * t * (3.0 - 2.0 * t);
    case FadeCurve::Exponential:
      return std::pow(10.0, 60.0 * (t - 1.0) / 20.0);
  }
  return t;
}

std::vector<SourceMargin> SourceMargins(const MixPlan& plan) {
  std::vector<int64_t> pre(plan.clips.size(), 0);
  std::vector<int64_t> post(plan.clips.size(), 0);
  for (const Crossfade& x : plan.crossfades) {
    if (x.from >= 0 && x.from < static_cast<int>(post.size())) {
      post[static_cast<size_t>(x.from)] =
          std::max(post[static_cast<size_t>(x.from)], x.durationUs);
    }
    if (x.to >= 0 && x.to < static_cast<int>(pre.size())) {
      pre[static_cast<size_t>(x.to)] = std::max(pre[static_cast<size_t>(x.to)], x.durationUs);
    }
  }
  std::vector<SourceMargin> margins(plan.clips.size());
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    const Clip& c = plan.clips[i];
    // The handles are on the timeline; the source holds `speed` times as much.
    if (c.speed != 1.0) {
      margins[i].beforeUs = static_cast<int64_t>(std::ceil(static_cast<double>(pre[i]) * c.speed)) +
                            kStretchContextUs;
      margins[i].afterUs = static_cast<int64_t>(std::ceil(static_cast<double>(post[i]) * c.speed)) +
                           kStretchContextUs;
    } else {
      margins[i].beforeUs = pre[i];
      margins[i].afterUs = post[i];
    }
  }
  return margins;
}

std::vector<SourceNeed> SourceNeeds(const MixPlan& plan) {
  const std::vector<SourceMargin> margins = SourceMargins(plan);
  std::vector<SourceNeed> needs;
  needs.reserve(plan.clips.size());
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    const Clip& c = plan.clips[i];
    SourceNeed n;
    n.ref = c.source;
    n.fromUs = std::max<int64_t>(0, c.sourceInUs - margins[i].beforeUs);
    n.toUs = c.sourceOutUs < 0 ? -1 : c.sourceOutUs + margins[i].afterUs;
    needs.push_back(n);
  }
  return needs;
}

Status CompileMix(const MixPlan& plan, const std::vector<SourcePtr>& sources,
                  CompiledMix* out) {
  if (out == nullptr || sources.size() != plan.clips.size()) {
    return Status::Fail(kErrMixInvalidPlan, "sources do not match the clips");
  }
  const int R = plan.sampleRate;
  CompiledMix m;
  m.sampleRate = R;
  m.channels = plan.channels;
  int64_t lastEnd = 0;
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    const Clip& c = plan.clips[i];
    const SourcePtr& src = sources[i];
    if (c.speed != 1.0) {
      return Status::Fail(kErrMixInvalidPlan,
                          Name(plan, static_cast<int>(i)) +
                              ": speed is resolved by PrepareMix before compiling");
    }
    if (!src || src->sampleRate != R) {
      return Status::Fail(kErrMixInvalidPlan, Name(plan, static_cast<int>(i)) + ": source");
    }
    const int64_t outUs = c.sourceOutUs >= 0 ? c.sourceOutUs : src->sourceEndUs;
    if (outUs <= c.sourceInUs) {
      return Status::Fail(kErrMixInvalidPlan,
                          Name(plan, static_cast<int>(i)) +
                              ": sourceInUs is at or past the end of the source");
    }
    CompiledClip k;
    k.source = src;
    k.start = FramesAt(c.startUs, R);
    k.end = FramesAt(c.startUs + (outUs - c.sourceInUs), R);
    k.activeStart = k.start;
    k.activeEnd = k.end;
    k.srcAtStart = FramesAt(c.sourceInUs - src->originUs, R);
    k.gain = c.gain;
    const float g = static_cast<float>(c.gain);
    if (plan.channels == 1) {
      if (src->channels == 1) {
        k.coef[0][0] = g;
      } else {
        k.coef[0][0] = 0.5f * g;
        k.coef[1][0] = 0.5f * g;
      }
    } else if (src->channels == 1) {
      const double theta = (c.pan + 1.0) * kHalfPi / 2.0;
      k.coef[0][0] = static_cast<float>(std::cos(theta) * c.gain);
      k.coef[0][1] = static_cast<float>(std::sin(theta) * c.gain);
    } else {
      k.coef[0][0] = static_cast<float>((c.pan > 0 ? 1.0 - c.pan : 1.0) * c.gain);
      k.coef[1][1] = static_cast<float>((c.pan < 0 ? 1.0 + c.pan : 1.0) * c.gain);
    }
    if (c.fadeIn.durationUs > 0) {
      k.fadeIn = {k.start, std::min(k.end, FramesAt(c.startUs + c.fadeIn.durationUs, R)),
                  c.fadeIn.curve};
    }
    if (c.fadeOut.durationUs > 0) {
      const int64_t endUs = c.startUs + (outUs - c.sourceInUs);
      k.fadeOut = {std::max(k.start, FramesAt(endUs - c.fadeOut.durationUs, R)), k.end,
                   c.fadeOut.curve};
    }
    for (const GainPoint& p : c.gainPoints) {
      k.gainPoints.push_back(
          {static_cast<double>(FramesAt(c.startUs + p.timeUs, R)), p.gain});
    }
    for (const MuteRange& mr : c.muteRanges) {
      k.mutes.emplace_back(FramesAt(c.startUs + mr.fromUs, R),
                           FramesAt(c.startUs + mr.toUs, R));
    }
    k.muteRamp = FramesAt(kMuteRampUs, R);
    lastEnd = std::max(lastEnd, k.end);
    m.clips.push_back(std::move(k));
  }
  for (const Crossfade& x : plan.crossfades) {
    CompiledClip& a = m.clips[static_cast<size_t>(x.from)];
    CompiledClip& b = m.clips[static_cast<size_t>(x.to)];
    if (a.end != b.start) {
      return Status::Fail(kErrMixInvalidPlan,
                          "crossfade " + Name(plan, x.from) + " -> " + Name(plan, x.to) +
                              ": the first clip must end where the second starts");
    }
    const int64_t d = FramesAt(x.durationUs, R);
    const int64_t handleA =
        std::max<int64_t>(0, a.source->frames - (a.srcAtStart + (a.end - a.start)));
    const int64_t handleB = std::max<int64_t>(0, b.srcAtStart);
    int64_t post = std::min(handleA, d - d / 2);
    const int64_t pre = std::min(handleB, d - post);
    post = std::min(handleA, d - pre);
    const int64_t seam = a.end;
    CrossfadeInfo info{x.from, x.to, seam - pre, seam + post};
    m.crossfades.push_back(info);
    if (pre + post <= 0) continue;
    const Ramp r{seam - pre, seam + post, x.curve};
    a.xOut.push_back(r);
    b.xIn.push_back(r);
    a.activeEnd = std::max(a.activeEnd, r.to);
    b.activeStart = std::min(b.activeStart, r.from);
  }
  for (const Ducking& dk : plan.ducking) {
    std::vector<std::pair<int64_t, int64_t>> keys;
    for (int t : dk.triggers) {
      const CompiledClip& k = m.clips[static_cast<size_t>(t)];
      keys.emplace_back(k.start, k.end);
    }
    MergeIntervals(&keys);
    DuckEnvelope env;
    env.amountDb = dk.amountDb;
    env.depth = DuckDepth(keys, static_cast<double>(FramesAt(
                                    static_cast<int64_t>(dk.attackMs * 1000.0), R)),
                          static_cast<double>(FramesAt(
                              static_cast<int64_t>(dk.releaseMs * 1000.0), R)));
    const int idx = static_cast<int>(m.ducks.size());
    m.ducks.push_back(std::move(env));
    for (int t : dk.targets) m.clips[static_cast<size_t>(t)].ducks.push_back(idx);
  }
  m.frames = plan.durationUs > 0 ? FramesAt(plan.durationUs, R) : lastEnd;
  *out = std::move(m);
  return Status::Ok();
}

void RenderMix(const CompiledMix& mix, int64_t from, int count, float* out) {
  const int C = mix.channels;
  std::memset(out, 0, static_cast<size_t>(count) * static_cast<size_t>(C) * sizeof(float));
  if (count <= 0) return;
  const int64_t to = from + count;
  for (const CompiledClip& k : mix.clips) {
    const SourceData& src = *k.source;
    // Frames that sound, have source material and lie in the mix.
    int64_t a = std::max({from, k.activeStart, int64_t{0}, k.start - k.srcAtStart});
    int64_t b = std::min({to, k.activeEnd, mix.frames, k.start - k.srcAtStart + src.frames});
    if (a >= b || src.data == nullptr) continue;
    const int S = src.channels;
    size_t gpCursor = 0;
    // No allocation on the render thread; cursors only speed up the lookup.
    constexpr size_t kCursors = 16;
    size_t duckCursor[kCursors] = {};
    size_t spare = 0;
    for (int64_t n = a; n < b; ++n) {
      double g = 1.0;
      if (k.fadeIn.to > k.fadeIn.from && n >= k.fadeIn.from && n < k.fadeIn.to) {
        g *= CurveValue(k.fadeIn.curve, static_cast<double>(n - k.fadeIn.from) /
                                            static_cast<double>(k.fadeIn.to - k.fadeIn.from));
      }
      if (k.fadeOut.to > k.fadeOut.from && n >= k.fadeOut.from && n < k.fadeOut.to) {
        g *= CurveValue(k.fadeOut.curve,
                        static_cast<double>(k.fadeOut.to - n) /
                            static_cast<double>(k.fadeOut.to - k.fadeOut.from));
      }
      for (const Ramp& r : k.xIn) {
        if (n < r.from) {
          g = 0;
        } else if (n < r.to) {
          const double t = static_cast<double>(n - r.from) / static_cast<double>(r.to - r.from);
          g *= r.curve == FadeCurve::EqualPower ? std::sin(t * kHalfPi) : t;
        }
      }
      for (const Ramp& r : k.xOut) {
        if (n >= r.to) {
          g = 0;
        } else if (n >= r.from) {
          const double t = static_cast<double>(n - r.from) / static_cast<double>(r.to - r.from);
          g *= r.curve == FadeCurve::EqualPower ? std::cos(t * kHalfPi) : 1.0 - t;
        }
      }
      if (!k.gainPoints.empty()) {
        g *= EnvAt(k.gainPoints, static_cast<double>(n), &gpCursor);
      }
      for (const auto& mr : k.mutes) {
        if (n >= mr.first && n < mr.second) {
          g = 0;
        } else if (k.muteRamp > 0 && n < mr.first && n >= mr.first - k.muteRamp) {
          g *= static_cast<double>(mr.first - n) / static_cast<double>(k.muteRamp);
        } else if (k.muteRamp > 0 && n >= mr.second && n < mr.second + k.muteRamp) {
          g *= static_cast<double>(n - mr.second + 1) / static_cast<double>(k.muteRamp);
        }
      }
      for (size_t d = 0; d < k.ducks.size(); ++d) {
        const DuckEnvelope& env = mix.ducks[static_cast<size_t>(k.ducks[d])];
        size_t* cur = d < kCursors ? &duckCursor[d] : &(spare = 0);
        const double depth = EnvAt(env.depth, static_cast<double>(n), cur);
        if (depth > 0) g *= std::pow(10.0, env.amountDb * depth / 20.0);
      }
      if (g == 0) continue;
      const float gf = static_cast<float>(g);
      const float* s = src.data + (k.srcAtStart + (n - k.start)) * S;
      float* o = out + (n - from) * C;
      for (int c = 0; c < C; ++c) {
        float acc = s[0] * k.coef[0][c];
        if (S > 1) acc += s[1] * k.coef[1][c];
        o[c] += acc * gf;
      }
    }
  }
}

Levels MeasureMix(const CompiledMix& mix, int64_t from, int64_t to) {
  Levels lv;
  from = std::max<int64_t>(0, from);
  to = std::min(to, mix.frames);
  if (to <= from) return lv;
  const int C = mix.channels;
  constexpr int kChunk = 4096;
  std::vector<float> buf(static_cast<size_t>(kChunk) * static_cast<size_t>(C));
  double sum[2] = {0, 0};
  for (int64_t pos = from; pos < to; pos += kChunk) {
    const int n = static_cast<int>(std::min<int64_t>(kChunk, to - pos));
    RenderMix(mix, pos, n, buf.data());
    for (int i = 0; i < n; ++i) {
      for (int c = 0; c < C; ++c) {
        const float v = buf[static_cast<size_t>(i) * C + c];
        lv.peak[c] = std::max(lv.peak[c], std::fabs(v));
        sum[c] += static_cast<double>(v) * v;
      }
    }
  }
  lv.frames = to - from;
  for (int c = 0; c < C; ++c) {
    lv.rms[c] = static_cast<float>(std::sqrt(sum[c] / static_cast<double>(lv.frames)));
  }
  return lv;
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
