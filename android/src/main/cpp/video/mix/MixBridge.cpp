#include "mix/MixBridge.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#include "mix/AudioMixer.h"
#include "mix/MixPlayer.h"
#include "preview/AudioFeeder.h"
#include "preview/PreviewPlayer.h"

namespace sherpa_onnx {
namespace video {
namespace mix {
namespace bridge {

namespace {

/** The mixer as a preview's sound: the preview's media time is mix time. */
class MixPreviewProvider : public preview::IPcmProvider {
 public:
  explicit MixPreviewProvider(std::shared_ptr<AudioMixer> m) : mixer_(std::move(m)) {}
  const std::string& mixerId() const { return mixer_->id(); }
  const std::shared_ptr<AudioMixer>& mixer() const { return mixer_; }
  int sampleRate() const override { return mixer_->sampleRate(); }
  int channels() const override { return mixer_->channels(); }
  void Seek(int64_t tUs) override {
    mixer_->engine().RequestSeek(FramesAt(std::max<int64_t>(0, tUs), mixer_->sampleRate()));
  }
  int Render(float* out, int frames, int64_t* ptsUs) override {
    MixEngine& e = mixer_->engine();
    frames = std::min(frames, MixEngine::kMaxBlock);
    const int64_t at = e.Render(out, frames);
    if (ptsUs) *ptsUs = at * 1000000LL / mixer_->sampleRate();
    const int64_t left = e.frames() - at;
    return static_cast<int>(std::clamp<int64_t>(left, 0, frames));
  }

 private:
  std::shared_ptr<AudioMixer> mixer_;
};

std::string Num(double v) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.9g", v);
  return buf;
}

std::string PlanJson(const AudioMixer& m) {
  auto plan = m.plan();
  std::ostringstream o;
  o << "{\"mixerId\":\"" << JsonEscape(m.id()) << "\",\"sampleRate\":" << m.sampleRate()
    << ",\"channels\":" << m.channels() << ",\"durationUs\":"
    << (plan ? plan->frames * 1000000LL / m.sampleRate() : 0) << ",\"crossfades\":[";
  if (plan) {
    for (size_t i = 0; i < plan->crossfades.size(); ++i) {
      const CrossfadeInfo& x = plan->crossfades[i];
      o << (i ? "," : "") << "{\"from\":" << x.from << ",\"to\":" << x.to
        << ",\"startUs\":" << x.startFrame * 1000000LL / m.sampleRate()
        << ",\"endUs\":" << x.endFrame * 1000000LL / m.sampleRate() << "}";
    }
  }
  o << "]}";
  return o.str();
}

std::shared_ptr<AudioMixer> Find(const std::string& id) {
  return MixRegistry::Instance().Get(id);
}

std::string NotFound(const std::string& id) {
  return ErrorJson(kErrMixNotFound, "audio mixer " + id + " not found");
}

std::string Fail(const Status& st) { return ErrorJson(st.errorCode, st.errorMessage); }

/** The preview that plays mixer `id`, if any. */
std::string PreviewOf(const std::string& id) {
  auto& previews = preview::PreviewRegistry::Instance();
  for (const auto& pid : previews.Ids()) {
    auto pv = previews.Get(pid);
    if (!pv) continue;
    auto* mine = dynamic_cast<MixPreviewProvider*>(pv->audioProvider().get());
    if (mine != nullptr && mine->mixerId() == id) return pid;
  }
  return {};
}

/** Gives every preview that plays mixer `id` its own track back. */
void DetachFromPreviews(const std::string& id) {
  auto& previews = preview::PreviewRegistry::Instance();
  for (const auto& pid : previews.Ids()) {
    auto pv = previews.Get(pid);
    if (!pv) continue;
    auto* mine = dynamic_cast<MixPreviewProvider*>(pv->audioProvider().get());
    if (mine != nullptr && mine->mixerId() == id) (void)pv->SetAudioProvider(nullptr);
  }
}

}  // namespace

std::shared_ptr<preview::IPcmProvider> MakePreviewProvider(std::shared_ptr<AudioMixer> mixer) {
  return std::make_shared<MixPreviewProvider>(std::move(mixer));
}

std::shared_ptr<AudioMixer> MixerOfProvider(const std::shared_ptr<preview::IPcmProvider>& p) {
  auto* mine = dynamic_cast<MixPreviewProvider*>(p.get());
  return mine != nullptr ? mine->mixer() : nullptr;
}

std::string JsonEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (const char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          o += buf;
        } else {
          o += c;
        }
    }
  }
  return o;
}

std::string ErrorJson(const std::string& code, const std::string& message) {
  return "{\"errorCode\":\"" + JsonEscape(code) + "\",\"message\":\"" + JsonEscape(message) +
         "\"}";
}

std::string Create(const std::vector<double>& numbers,
                   const std::vector<std::string>& strings,
                   const std::string& spoolDir) {
  MixPlan plan;
  auto st = DecodeMixPlanWire(numbers, strings, &plan);
  if (!st.ok) return Fail(st);
  auto m = AudioMixer::Create(plan, spoolDir, nullptr);
  if (!m.ok()) return Fail(m.status);
  MixRegistry::Instance().Add(m.value);
  return PlanJson(*m.value);
}

std::string Update(const std::string& id, const std::vector<double>& numbers,
                   const std::vector<std::string>& strings) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  MixPlan plan;
  auto st = DecodeMixPlanWire(numbers, strings, &plan);
  if (!st.ok) return Fail(st);
  st = m->Update(plan, nullptr);
  if (!st.ok) return Fail(st);
  return PlanJson(*m);
}

std::string RenderToBuffer(const std::string& id, int64_t fromUs, int64_t toUs,
                           const std::string& spoolDir) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  auto plan = m->plan();
  if (!plan) return ErrorJson(kErrMixInvalidPlan, "no plan");
  const int64_t from = FramesAt(std::max<int64_t>(0, fromUs), m->sampleRate());
  const int64_t to = toUs < 0 ? -1 : FramesAt(toUs, m->sampleRate());
  auto r = RenderMixToBuffer(*plan, from, to, spoolDir, nullptr);
  if (!r.ok()) return Fail(r.status);
  return "{\"bufferId\":\"" + JsonEscape(r.value) + "\"}";
}

std::string Measure(const std::string& id, const std::vector<int64_t>& ranges) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  auto plan = m->plan();
  if (!plan) return ErrorJson(kErrMixInvalidPlan, "no plan");
  std::ostringstream o;
  o << "{\"levels\":[";
  for (size_t i = 0; i + 1 < ranges.size(); i += 2) {
    const Levels lv = MeasureMix(*plan, FramesAt(ranges[i], m->sampleRate()),
                                 FramesAt(ranges[i + 1], m->sampleRate()));
    const int r = plan->channels > 1 ? 1 : 0;
    o << (i ? "," : "") << "[" << Num(lv.peak[0]) << "," << Num(lv.peak[r]) << ","
      << Num(lv.rms[0]) << "," << Num(lv.rms[r]) << "]";
  }
  o << "]}";
  return o.str();
}

std::string StatusJson(const std::string& id) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  size_t ram = 0;
  size_t mapped = 0;
  m->Memory(&ram, &mapped);
  auto plan = m->plan();
  std::ostringstream o;
  o << "{\"mixerId\":\"" << JsonEscape(id) << "\",\"sampleRate\":" << m->sampleRate()
    << ",\"channels\":" << m->channels() << ",\"durationUs\":"
    << (plan ? plan->frames * 1000000LL / m->sampleRate() : 0)
    << ",\"clips\":" << (plan ? plan->clips.size() : 0) << ",\"ramBytes\":" << ram
    << ",\"mappedBytes\":" << mapped << ",\"planSwaps\":" << m->engine().swaps();
  auto p = m->player();
  if (p) {
    const MixPlayerStats s = p->Stats();
    o << ",\"output\":true,\"state\":\"" << s.state << "\",\"positionUs\":" << s.positionUs
      << ",\"underruns\":" << s.underruns << ",\"outputUnderruns\":" << s.outputUnderruns
      << ",\"aheadMs\":" << Num(s.aheadMs) << ",\"renderMsMean\":" << Num(s.renderMsMean)
      << ",\"renderMsMax\":" << Num(s.renderMsMax) << ",\"blocks\":" << s.blocks;
  } else {
    const std::string preview = PreviewOf(id);
    if (!preview.empty()) o << ",\"previewPlayerId\":\"" << JsonEscape(preview) << "\"";
    o << ",\"output\":false,\"state\":\"idle\",\"positionUs\":"
      << m->engine().cursor() * 1000000LL / m->sampleRate()
      << ",\"underruns\":0,\"outputUnderruns\":-1,\"aheadMs\":0,\"renderMsMean\":0,"
         "\"renderMsMax\":0,\"blocks\":0";
  }
  o << "}";
  return o.str();
}

bool HasPlayer(const std::string& id) {
  auto m = Find(id);
  return m && m->player();
}

std::string OpenPlayer(const std::string& id,
                       std::unique_ptr<preview::IAudioRenderer> output,
                       std::unique_ptr<preview::IPlaybackClock> clock) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  const std::string preview = PreviewOf(id);
  if (!preview.empty()) {
    return ErrorJson(kErrMixOutputFailed, "the mixer plays in preview " + preview +
                                              "; detach it first");
  }
  auto p = std::make_shared<MixPlayer>(m, std::move(output), std::move(clock));
  auto st = p->Open();
  if (!st.ok) return Fail(st);
  m->SetPlayer(p);
  return StatusJson(id);
}

std::string Command(const std::string& id, const std::string& command, double arg) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  auto p = m->player();
  if (!p) {
    const std::string preview = PreviewOf(id);
    // A mixer that never played is not playing: pause changes nothing, as on a
    // paused one. In a preview the preview's controls drive it.
    if (command == "pause" && preview.empty()) return StatusJson(id);
    return ErrorJson(kErrMixOutputFailed,
                     preview.empty() ? "the mixer has no audio output"
                                     : "the mixer plays in preview " + preview +
                                           " (use the preview's controls)");
  }
  if (command == "play") {
    p->Play();
  } else if (command == "pause") {
    p->Pause();
  } else if (command == "seek") {
    p->Seek(static_cast<int64_t>(arg));
  } else if (command == "volume") {
    p->SetVolume(static_cast<float>(arg));
  } else {
    return ErrorJson(kErrMixInvalidPlan, "unknown mixer command " + command);
  }
  return StatusJson(id);
}

void NotifyAppBackground() {
  for (const auto& m : MixRegistry::Instance().All()) {
    if (auto p = m->player()) p->AppBackground();
  }
}

void NotifyAppForeground() {
  for (const auto& m : MixRegistry::Instance().All()) {
    if (auto p = m->player()) p->AppForeground();
  }
}

std::string AttachPreview(const std::string& id, const std::string& playerId) {
  auto m = Find(id);
  if (!m) return NotFound(id);
  if (playerId.empty()) {
    DetachFromPreviews(id);
    return StatusJson(id);
  }
  auto pv = preview::PreviewRegistry::Instance().Get(playerId);
  if (!pv) return ErrorJson(kErrPreviewNotFound, "preview " + playerId + " not found");
  // One playhead per mixer: its own output stops while a preview plays it, and
  // a preview that played it before gives it up (the engine renders on one
  // thread only).
  m->SetPlayer(nullptr);
  const std::string current = PreviewOf(id);
  if (current == playerId) return StatusJson(id);
  if (!current.empty()) DetachFromPreviews(id);
  auto st = pv->SetAudioProvider(std::make_shared<MixPreviewProvider>(m));
  if (!st.ok) return Fail(st);
  return StatusJson(id);
}

std::string Release(const std::string& id) {
  auto m = Find(id);
  if (!m) return "{}";
  DetachFromPreviews(id);
  MixRegistry::Instance().Release(id);
  return "{}";
}

}  // namespace bridge
}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
