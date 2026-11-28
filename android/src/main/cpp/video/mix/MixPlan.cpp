#include "mix/MixPlan.h"

#include <cmath>
#include <set>

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

constexpr int kWireVersion = 1;
constexpr size_t kHeader = 7;
constexpr size_t kClipFixed = 16;
constexpr size_t kDuckFixed = 5;
constexpr size_t kXfadeFixed = 4;
// Above this a plan is not a mix anyone builds by hand (and µs stay exact in a double).
constexpr int kMaxClips = 4096;
constexpr int kMaxPoints = 100000;
constexpr double kMaxUs = 9.0e15;
/** The longest ducking ramp (60 s). */
constexpr double kMaxRampUs = 60.0e6;

Status Bad(const std::string& message) {
  return Status::Fail(kErrMixInvalidPlan, message);
}

bool IsInt(double v) {
  return std::isfinite(v) && std::floor(v) == v && std::fabs(v) <= kMaxUs;
}

bool CurveFrom(double v, FadeCurve* out) {
  if (!IsInt(v) || v < 0 || v > 3) return false;
  *out = static_cast<FadeCurve>(static_cast<int>(v));
  return true;
}

class Reader {
 public:
  explicit Reader(const std::vector<double>& v) : v_(v) {}
  bool Has(size_t n) const { return pos_ + n <= v_.size(); }
  double Next() { return v_[pos_++]; }
  size_t pos() const { return pos_; }

 private:
  const std::vector<double>& v_;
  size_t pos_ = 0;
};

std::string ClipName(const MixPlan& plan, int i) {
  if (i >= 0 && i < static_cast<int>(plan.clips.size()) &&
      !plan.clips[static_cast<size_t>(i)].id.empty()) {
    return "clip '" + plan.clips[static_cast<size_t>(i)].id + "'";
  }
  return "clip " + std::to_string(i);
}

}  // namespace

Status DecodeMixPlanWire(const std::vector<double>& numbers,
                         const std::vector<std::string>& strings,
                         MixPlan* out) {
  if (out == nullptr) return Bad("no plan");
  *out = MixPlan{};
  Reader r(numbers);
  if (!r.Has(kHeader)) return Bad("plan header");
  const double version = r.Next();
  if (version != kWireVersion) return Bad("plan wire version");
  const double rate = r.Next();
  const double channels = r.Next();
  const double durationUs = r.Next();
  const double clipCount = r.Next();
  const double duckCount = r.Next();
  const double xfadeCount = r.Next();
  if (!IsInt(rate) || !IsInt(channels) || !IsInt(durationUs) ||
      !IsInt(clipCount) || !IsInt(duckCount) || !IsInt(xfadeCount) ||
      clipCount < 0 || clipCount > kMaxClips || duckCount < 0 ||
      duckCount > kMaxClips || xfadeCount < 0 || xfadeCount > kMaxClips) {
    return Bad("plan header values");
  }
  out->sampleRate = static_cast<int>(rate);
  out->channels = static_cast<int>(channels);
  out->durationUs = static_cast<int64_t>(durationUs);
  const int nClips = static_cast<int>(clipCount);
  if (strings.size() < static_cast<size_t>(nClips)) {
    return Bad("plan strings: one id per clip");
  }
  out->clips.resize(static_cast<size_t>(nClips));
  for (int i = 0; i < nClips; ++i) {
    Clip& c = out->clips[static_cast<size_t>(i)];
    c.id = strings[static_cast<size_t>(i)];
    if (!r.Has(kClipFixed)) return Bad(ClipName(*out, i) + ": truncated");
    double v[kClipFixed];
    for (double& x : v) x = r.Next();
    const double kind = v[0];
    const double strIndex = v[1];
    if (!IsInt(kind) || kind < 0 || kind > 2 || !IsInt(strIndex) ||
        strIndex < nClips || strIndex >= static_cast<double>(strings.size())) {
      return Bad(ClipName(*out, i) + ": source");
    }
    c.source.kind = static_cast<SourceKind>(static_cast<int>(kind));
    c.source.ref = strings[static_cast<size_t>(strIndex)];
    if (!IsInt(v[2]) || !IsInt(v[3]) || !IsInt(v[4]) || !IsInt(v[5]) ||
        !IsInt(v[8]) || !IsInt(v[10]) || !IsInt(v[14]) || !IsInt(v[15])) {
      return Bad(ClipName(*out, i) + ": times must be whole µs");
    }
    c.source.track = static_cast<int>(v[2]);
    c.sourceInUs = static_cast<int64_t>(v[3]);
    c.sourceOutUs = static_cast<int64_t>(v[4]);
    c.startUs = static_cast<int64_t>(v[5]);
    c.gain = v[6];
    c.pan = v[7];
    c.fadeIn.durationUs = static_cast<int64_t>(v[8]);
    if (!CurveFrom(v[9], &c.fadeIn.curve)) return Bad(ClipName(*out, i) + ": fadeIn curve");
    c.fadeOut.durationUs = static_cast<int64_t>(v[10]);
    if (!CurveFrom(v[11], &c.fadeOut.curve)) {
      return Bad(ClipName(*out, i) + ": fadeOut curve");
    }
    c.speed = v[12];
    c.keepPitch = v[13] != 0;
    const double nPoints = v[14];
    const double nMutes = v[15];
    if (nPoints < 0 || nPoints > kMaxPoints || nMutes < 0 || nMutes > kMaxPoints) {
      return Bad(ClipName(*out, i) + ": point counts");
    }
    if (!r.Has(static_cast<size_t>(nPoints) * 2 + static_cast<size_t>(nMutes) * 2)) {
      return Bad(ClipName(*out, i) + ": truncated points");
    }
    for (int k = 0; k < static_cast<int>(nPoints); ++k) {
      GainPoint p;
      const double t = r.Next();
      p.gain = r.Next();
      if (!IsInt(t)) return Bad(ClipName(*out, i) + ": gain point time");
      p.timeUs = static_cast<int64_t>(t);
      c.gainPoints.push_back(p);
    }
    for (int k = 0; k < static_cast<int>(nMutes); ++k) {
      MuteRange m;
      const double a = r.Next();
      const double b = r.Next();
      if (!IsInt(a) || !IsInt(b)) return Bad(ClipName(*out, i) + ": mute range");
      m.fromUs = static_cast<int64_t>(a);
      m.toUs = static_cast<int64_t>(b);
      c.muteRanges.push_back(m);
    }
  }
  auto clipIndex = [&](double v, int* idx) {
    if (!IsInt(v) || v < 0 || v >= nClips) return false;
    *idx = static_cast<int>(v);
    return true;
  };
  for (int d = 0; d < static_cast<int>(duckCount); ++d) {
    if (!r.Has(kDuckFixed)) return Bad("ducking " + std::to_string(d) + ": truncated");
    const double nTargets = r.Next();
    const double nTriggers = r.Next();
    Ducking dk;
    dk.amountDb = r.Next();
    const double attackUs = r.Next();
    const double releaseUs = r.Next();
    if (!IsInt(attackUs) || !IsInt(releaseUs) || attackUs < 0 || releaseUs < 0 ||
        attackUs > kMaxRampUs || releaseUs > kMaxRampUs) {
      return Bad("ducking " + std::to_string(d) + ": attackUs / releaseUs must be whole µs 0..60000000");
    }
    dk.attackUs = static_cast<int64_t>(attackUs);
    dk.releaseUs = static_cast<int64_t>(releaseUs);
    if (!IsInt(nTargets) || !IsInt(nTriggers) || nTargets < 0 || nTriggers < 0 ||
        nTargets > kMaxClips || nTriggers > kMaxClips ||
        !r.Has(static_cast<size_t>(nTargets + nTriggers))) {
      return Bad("ducking " + std::to_string(d) + ": clip lists");
    }
    for (int k = 0; k < static_cast<int>(nTargets); ++k) {
      int idx = -1;
      if (!clipIndex(r.Next(), &idx)) return Bad("ducking " + std::to_string(d) + ": target");
      dk.targets.push_back(idx);
    }
    for (int k = 0; k < static_cast<int>(nTriggers); ++k) {
      int idx = -1;
      if (!clipIndex(r.Next(), &idx)) return Bad("ducking " + std::to_string(d) + ": trigger");
      dk.triggers.push_back(idx);
    }
    out->ducking.push_back(std::move(dk));
  }
  for (int x = 0; x < static_cast<int>(xfadeCount); ++x) {
    if (!r.Has(kXfadeFixed)) return Bad("crossfade " + std::to_string(x) + ": truncated");
    Crossfade cf;
    if (!clipIndex(r.Next(), &cf.from) || !clipIndex(r.Next(), &cf.to)) {
      return Bad("crossfade " + std::to_string(x) + ": clips");
    }
    const double dur = r.Next();
    if (!IsInt(dur)) return Bad("crossfade " + std::to_string(x) + ": durationUs");
    cf.durationUs = static_cast<int64_t>(dur);
    if (!CurveFrom(r.Next(), &cf.curve)) {
      return Bad("crossfade " + std::to_string(x) + ": curve");
    }
    out->crossfades.push_back(cf);
  }
  if (r.pos() != numbers.size()) return Bad("plan has trailing values");
  return ValidateMixPlan(*out);
}

Status ValidateMixPlan(const MixPlan& plan) {
  if (plan.sampleRate < 8000 || plan.sampleRate > 192000) {
    return Bad("sampleRate must be 8000..192000");
  }
  if (plan.channels != 1 && plan.channels != 2) {
    return Bad("channels must be 1 or 2");
  }
  if (plan.durationUs < -1 || plan.durationUs == 0) {
    return Bad("durationUs must be > 0 (or omitted)");
  }
  std::set<std::string> ids;
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    const Clip& c = plan.clips[i];
    const std::string name = ClipName(plan, static_cast<int>(i));
    if (!c.id.empty() && !ids.insert(c.id).second) {
      return Bad(name + ": duplicate id");
    }
    if (c.source.ref.empty()) return Bad(name + ": source");
    if (c.source.track != 0) {
      return Bad(name + ": only track 0 (the clip's audio track) exists");
    }
    if (!std::isfinite(c.speed) || c.speed < 0.25 || c.speed > 4.0) {
      return Bad(name + ": speed must be 0.25..4");
    }
    if (c.sourceInUs < 0) return Bad(name + ": sourceInUs must be >= 0");
    if (c.sourceOutUs >= 0 && c.sourceOutUs <= c.sourceInUs) {
      return Bad(name + ": sourceOutUs must be > sourceInUs");
    }
    if (c.startUs < 0) return Bad(name + ": startUs must be >= 0");
    if (!std::isfinite(c.gain) || c.gain < 0 || c.gain > 16) {
      return Bad(name + ": gain must be 0..16");
    }
    if (!std::isfinite(c.pan) || c.pan < -1 || c.pan > 1) {
      return Bad(name + ": pan must be -1..1");
    }
    if (c.fadeIn.durationUs < 0 || c.fadeOut.durationUs < 0) {
      return Bad(name + ": fade durations must be >= 0");
    }
    for (size_t k = 0; k < c.gainPoints.size(); ++k) {
      const GainPoint& p = c.gainPoints[k];
      if (!std::isfinite(p.gain) || p.gain < 0 || p.gain > 16) {
        return Bad(name + ": gainPoints gain must be 0..16");
      }
      if (k > 0 && p.timeUs < c.gainPoints[k - 1].timeUs) {
        return Bad(name + ": gainPoints must be in time order");
      }
    }
    for (const MuteRange& m : c.muteRanges) {
      if (m.toUs <= m.fromUs) return Bad(name + ": muteRanges need fromUs < toUs");
    }
  }
  for (size_t d = 0; d < plan.ducking.size(); ++d) {
    const Ducking& dk = plan.ducking[d];
    const std::string name = "ducking " + std::to_string(d);
    if (dk.targets.empty() || dk.triggers.empty()) {
      return Bad(name + ": needs targets and triggers");
    }
    if (!std::isfinite(dk.amountDb) || dk.amountDb > 0 || dk.amountDb < -120) {
      return Bad(name + ": amountDb must be -120..0");
    }
    if (dk.attackUs < 0 || dk.releaseUs < 0 || dk.attackUs > kMaxRampUs ||
        dk.releaseUs > kMaxRampUs) {
      return Bad(name + ": attackUs / releaseUs must be 0..60000000");
    }
    for (int t : dk.targets) {
      for (int g : dk.triggers) {
        if (t == g) return Bad(name + ": a clip cannot duck itself");
      }
    }
  }
  for (size_t x = 0; x < plan.crossfades.size(); ++x) {
    const Crossfade& cf = plan.crossfades[x];
    const std::string name = "crossfade " + std::to_string(x);
    if (cf.from == cf.to) return Bad(name + ": from and to are the same clip");
    if (cf.durationUs <= 0) return Bad(name + ": durationUs must be > 0");
    if (cf.curve != FadeCurve::EqualPower && cf.curve != FadeCurve::Linear) {
      return Bad(name + ": curve must be equalPower or linear");
    }
  }
  return Status::Ok();
}

void EncodeMixPlanWire(const MixPlan& plan, std::vector<double>* numbers,
                       std::vector<std::string>* strings) {
  numbers->clear();
  strings->clear();
  numbers->insert(numbers->end(),
                  {static_cast<double>(kWireVersion), static_cast<double>(plan.sampleRate),
                   static_cast<double>(plan.channels), static_cast<double>(plan.durationUs),
                   static_cast<double>(plan.clips.size()),
                   static_cast<double>(plan.ducking.size()),
                   static_cast<double>(plan.crossfades.size())});
  for (const Clip& c : plan.clips) strings->push_back(c.id);
  for (const Clip& c : plan.clips) {
    const double strIndex = static_cast<double>(strings->size());
    strings->push_back(c.source.ref);
    numbers->insert(
        numbers->end(),
        {static_cast<double>(c.source.kind), strIndex, static_cast<double>(c.source.track),
         static_cast<double>(c.sourceInUs), static_cast<double>(c.sourceOutUs),
         static_cast<double>(c.startUs), c.gain, c.pan,
         static_cast<double>(c.fadeIn.durationUs), static_cast<double>(c.fadeIn.curve),
         static_cast<double>(c.fadeOut.durationUs), static_cast<double>(c.fadeOut.curve),
         c.speed, c.keepPitch ? 1.0 : 0.0, static_cast<double>(c.gainPoints.size()),
         static_cast<double>(c.muteRanges.size())});
    for (const GainPoint& p : c.gainPoints) {
      numbers->push_back(static_cast<double>(p.timeUs));
      numbers->push_back(p.gain);
    }
    for (const MuteRange& m : c.muteRanges) {
      numbers->push_back(static_cast<double>(m.fromUs));
      numbers->push_back(static_cast<double>(m.toUs));
    }
  }
  for (const Ducking& d : plan.ducking) {
    numbers->insert(numbers->end(),
                    {static_cast<double>(d.targets.size()),
                     static_cast<double>(d.triggers.size()), d.amountDb,
                     static_cast<double>(d.attackUs), static_cast<double>(d.releaseUs)});
    for (int t : d.targets) numbers->push_back(t);
    for (int t : d.triggers) numbers->push_back(t);
  }
  for (const Crossfade& x : plan.crossfades) {
    numbers->insert(numbers->end(),
                    {static_cast<double>(x.from), static_cast<double>(x.to),
                     static_cast<double>(x.durationUs), static_cast<double>(x.curve)});
  }
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
