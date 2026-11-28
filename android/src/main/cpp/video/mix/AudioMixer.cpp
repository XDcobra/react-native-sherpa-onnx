#include "mix/AudioMixer.h"

#include <algorithm>
#include <cstdio>
#include <unistd.h>

#include "AudioRegistry.h"
#include "PaOfflineEntry.h"
#include "core/Uuid.h"
#include "mix/MixPlayer.h"
#include "mix/MixStretch.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

/**
 * Stretches the part of `src` clip `i` plays (plus handles and context) and
 * rewrites `*clip` to play the result at speed 1: in / out divided by the
 * speed, so the clip covers `(out - in) / speed` of the timeline.
 */
Result<SourcePtr> ResolveSpeed(const MixPlan& plan, int i, const SourceMargin& margin,
                               const SourcePtr& src, SourceStore* store,
                               std::atomic<bool>* cancel, Clip* clip) {
  Result<SourcePtr> r;
  const Clip& c = plan.clips[static_cast<size_t>(i)];
  const int R = plan.sampleRate;
  const double s = c.speed;
  const std::string name = c.id.empty() ? "clip " + std::to_string(i) : "clip '" + c.id + "'";
  if (!src || src->sampleRate != R) {
    r.status = Status::Fail(kErrMixInvalidPlan, name + ": source");
    return r;
  }
  const int64_t outUs = c.sourceOutUs >= 0 ? c.sourceOutUs : src->sourceEndUs;
  if (outUs <= c.sourceInUs) {
    r.status = Status::Fail(kErrMixInvalidPlan,
                            name + ": sourceInUs is at or past the end of the source");
    return r;
  }
  const int64_t inF = FramesAt(c.sourceInUs - src->originUs, R);
  const int64_t outF = FramesAt(outUs - src->originUs, R);
  const int64_t a = std::clamp<int64_t>(inF - FramesAt(margin.beforeUs, R), 0, src->frames);
  const int64_t b = std::clamp<int64_t>(outF + FramesAt(margin.afterUs, R), 0, src->frames);
  // The clip's new place on the stretched time axis.
  const int64_t inP = static_cast<int64_t>(std::llround(static_cast<double>(c.sourceInUs) / s));
  const int64_t lenP =
      static_cast<int64_t>(std::llround(static_cast<double>(outUs - c.sourceInUs) / s));
  clip->sourceInUs = inP;
  clip->sourceOutUs = inP + lenP;
  clip->speed = 1.0;
  clip->keepPitch = true;
  if (b <= a) {
    // The source does not reach the clip: silence of the right length.
    auto empty = std::make_shared<SourceData>();
    empty->sampleRate = R;
    empty->channels = src->channels;
    empty->originUs = inP;
    empty->sourceEndUs = inP + lenP;
    r.value = std::move(empty);
    return r;
  }
  const int64_t q = StretchedFrames(inF - a, s);
  const int64_t originP =
      inP - static_cast<int64_t>(std::llround(static_cast<double>(q) * 1e6 / R));
  auto stretched =
      store->Stretch(src, a, b, s, c.keepPitch, originP, inP + lenP, cancel);
  if (!stretched.ok()) {
    r.status = stretched.status;
    r.status.errorMessage = name + ": " + r.status.errorMessage;
    return r;
  }
  return stretched;
}

}  // namespace

Result<CompiledPtr> PrepareMix(const MixPlan& plan, SourceStore* store,
                               std::atomic<bool>* cancel) {
  Result<CompiledPtr> r;
  auto st = ValidateMixPlan(plan);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  if (plan.sampleRate != store->sampleRate()) {
    r.status = Status::Fail(kErrMixInvalidPlan, "plan rate differs from the mixer's");
    return r;
  }
  const auto needs = SourceNeeds(plan);
  std::vector<SourcePtr> sources;
  sources.reserve(needs.size());
  for (size_t i = 0; i < needs.size(); ++i) {
    if (cancel != nullptr && cancel->load()) {
      r.status = Status::Fail(kErrCancelled, "mix prepare");
      return r;
    }
    auto src = store->Acquire(needs[i], cancel);
    if (!src.ok()) {
      const std::string& id = plan.clips[i].id;
      r.status = src.status;
      r.status.errorMessage =
          (id.empty() ? "clip " + std::to_string(i) : "clip '" + id + "'") + ": " +
          r.status.errorMessage;
      return r;
    }
    sources.push_back(std::move(src.value));
  }
  // Clips with a speed become sources of their own on the timeline: the
  // render never stretches, so it stays a pure function of the frame index
  // (seek anywhere, any block split, the same samples live and offline).
  MixPlan effective;
  const MixPlan* use = &plan;
  const std::vector<SourcePtr> bases = sources;
  const auto margins = SourceMargins(plan);
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    const Clip& c = plan.clips[i];
    if (c.speed == 1.0) continue;
    if (cancel != nullptr && cancel->load()) {
      r.status = Status::Fail(kErrCancelled, "mix prepare");
      return r;
    }
    if (use == &plan) {
      effective = plan;
      use = &effective;
    }
    auto resolved = ResolveSpeed(plan, static_cast<int>(i), margins[i], sources[i], store,
                                 cancel, &effective.clips[i]);
    if (!resolved.ok()) {
      r.status = resolved.status;
      return r;
    }
    sources[i] = std::move(resolved.value);
  }
  auto compiled = std::make_shared<CompiledMix>();
  st = CompileMix(*use, sources, compiled.get());
  if (!st.ok) {
    r.status = st;
    return r;
  }
  for (size_t i = 0; i < plan.clips.size(); ++i) {
    if (plan.clips[i].speed != 1.0) compiled->clips[i].base = bases[i];
  }
  r.value = std::move(compiled);
  return r;
}

AudioMixer::AudioMixer(int rate, int channels, const std::string& spoolDir)
    : id_("mix_" + UuidV4()),
      rate_(rate),
      channels_(channels),
      store_(rate, 2, spoolDir),
      engine_(std::make_shared<MixEngine>(rate, channels)) {}

AudioMixer::~AudioMixer() {
  std::shared_ptr<MixPlayer> p;
  {
    std::lock_guard<std::mutex> lock(mu_);
    p = std::move(player_);
  }
  if (p) p->Stop();
}

Result<std::shared_ptr<AudioMixer>> AudioMixer::Create(const MixPlan& plan,
                                                       const std::string& spoolDir,
                                                       std::atomic<bool>* cancel) {
  Result<std::shared_ptr<AudioMixer>> r;
  auto st = ValidateMixPlan(plan);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  std::shared_ptr<AudioMixer> m(new AudioMixer(plan.sampleRate, plan.channels, spoolDir));
  st = m->Update(plan, cancel);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  r.value = std::move(m);
  return r;
}

Status AudioMixer::Update(const MixPlan& plan, std::atomic<bool>* cancel) {
  if (plan.sampleRate != rate_ || plan.channels != channels_) {
    return Status::Fail(kErrMixInvalidPlan,
                        "a mixer keeps its sampleRate and channels; create a new one");
  }
  // One update at a time; the render thread is never blocked by this.
  std::lock_guard<std::mutex> updating(updateMu_);
  auto compiled = PrepareMix(plan, &store_, cancel);
  if (!compiled.ok()) return compiled.status;
  {
    std::lock_guard<std::mutex> lock(mu_);
    plan_ = compiled.value;
  }
  engine_->Publish(compiled.value);
  return Status::Ok();
}

CompiledPtr AudioMixer::plan() const {
  std::lock_guard<std::mutex> lock(mu_);
  return plan_;
}

void AudioMixer::Memory(size_t* ramBytes, size_t* mappedBytes) {
  engine_->Collect();
  store_.Memory(ramBytes, mappedBytes);
}

std::shared_ptr<MixPlayer> AudioMixer::player() const {
  std::lock_guard<std::mutex> lock(mu_);
  return player_;
}

void AudioMixer::SetPlayer(std::shared_ptr<MixPlayer> p) {
  std::shared_ptr<MixPlayer> old;
  {
    std::lock_guard<std::mutex> lock(mu_);
    old = std::move(player_);
    player_ = std::move(p);
  }
  if (old) old->Stop();
}

MixRegistry& MixRegistry::Instance() {
  static MixRegistry r;
  return r;
}

void MixRegistry::Add(std::shared_ptr<AudioMixer> m) {
  std::lock_guard<std::mutex> lock(mu_);
  map_[m->id()] = std::move(m);
}

std::shared_ptr<AudioMixer> MixRegistry::Get(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = map_.find(id);
  return it == map_.end() ? nullptr : it->second;
}

std::vector<std::shared_ptr<AudioMixer>> MixRegistry::All() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::shared_ptr<AudioMixer>> out;
  out.reserve(map_.size());
  for (const auto& kv : map_) out.push_back(kv.second);
  return out;
}

bool MixRegistry::Release(const std::string& id) {
  std::shared_ptr<AudioMixer> m;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return false;
    m = std::move(it->second);
    map_.erase(it);
  }
  m->SetPlayer(nullptr);
  return true;
}

int64_t MixPcmSource::Read(int64_t offset, float* dst, int64_t count) {
  if (offset < 0 || count <= 0 || offset >= mix_->frames) return 0;
  count = std::min(count, mix_->frames - offset);
  constexpr int64_t kChunk = 1 << 16;
  int64_t done = 0;
  while (done < count) {
    const int n = static_cast<int>(std::min(kChunk, count - done));
    RenderMix(*mix_, offset + done, n, dst + done * mix_->channels);
    done += n;
  }
  return count;
}

MixPlan CompositionMixPlan(const ExportPlan& plan, const std::vector<CompositionAudioSource>& sources,
                           const std::vector<CompositionLayerSound>& layers, int rate,
                           int channels) {
  MixPlan mp;
  mp.sampleRate = rate;
  mp.channels = channels;
  mp.durationUs = plan.durationUs;
  auto audible = [&](int k) {
    return k >= 0 && static_cast<size_t>(k) < sources.size() && sources[k].hasAudio &&
           !sources[k].id.empty();
  };
  for (size_t i = 0; i < plan.pieces.size(); ++i) {
    const ExportPiece& p = plan.pieces[i];
    if (p.blank || !audible(p.source)) continue;
    Clip c;
    c.id = "piece" + std::to_string(i);
    c.source.kind = SourceKind::Video;
    c.source.ref = sources[p.source].id;
    c.sourceInUs = p.srcFromUs;
    c.sourceOutUs = p.srcToUs;
    c.startUs = p.outStartUs;
    mp.clips.push_back(std::move(c));
  }
  for (size_t i = 0; i < layers.size(); ++i) {
    const CompositionLayerSound& l = layers[i];
    if (!audible(l.source) || l.volume <= 0 || l.toUs <= l.fromUs || l.fromUs >= plan.durationUs) {
      continue;
    }
    const int64_t toUs = std::min(l.toUs, plan.durationUs);
    Clip c;
    c.id = "layer" + std::to_string(i);
    c.source.kind = SourceKind::Video;
    c.source.ref = sources[l.source].id;
    c.sourceInUs = l.sourceInUs;
    c.sourceOutUs = l.sourceInUs + (toUs - l.fromUs);
    const int64_t end = sources[l.source].audioEndUs;
    if (end > 0) c.sourceOutUs = std::min(c.sourceOutUs, end);
    if (c.sourceOutUs <= c.sourceInUs) continue;
    c.startUs = l.fromUs;
    c.gain = l.volume;
    mp.clips.push_back(std::move(c));
  }
  return mp;
}

MixPlan TrackMixPlan(const ExportPlan& plan, const std::string& videoId, int rate,
                     int channels) {
  MixPlan mp;
  mp.sampleRate = rate;
  mp.channels = channels;
  mp.durationUs = plan.durationUs;
  for (size_t i = 0; i < plan.pieces.size(); ++i) {
    const ExportPiece& p = plan.pieces[i];
    if (p.blank) continue;
    Clip c;
    c.id = "piece" + std::to_string(i);
    c.source.kind = SourceKind::Video;
    c.source.ref = videoId;
    c.sourceInUs = p.srcFromUs;
    c.sourceOutUs = p.srcToUs;
    c.startUs = p.outStartUs;
    mp.clips.push_back(std::move(c));
  }
  return mp;
}

Result<std::shared_ptr<ExportPcmSource>> BufferMixSource(const std::string& bufferId) {
  Result<std::shared_ptr<ExportPcmSource>> r;
  PaOfflineSampleView view;
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(bufferId, -1, -1, &view, &code, &message) ||
      !view.entry) {
    r.status = Status::Fail(kErrInvalidArgument,
                            "audio buffer " + bufferId + ": " +
                                (message.empty() ? code : message));
    return r;
  }
  const int ch = view.entry->channelCount;
  if (ch != 1 && ch != 2) {
    r.status = Status::Fail(kErrInvalidArgument,
                            "audio buffer " + bufferId + " must be mono or stereo");
    return r;
  }
  if (view.sampleRate <= 0 || view.count == 0 || view.data == nullptr) {
    r.status = Status::Fail(kErrInvalidArgument, "audio buffer " + bufferId + " is empty");
    return r;
  }
  MixPlan plan;
  plan.sampleRate = view.sampleRate;
  plan.channels = ch;
  Clip c;
  c.id = "buffer";
  c.source.kind = SourceKind::Buffer;
  c.source.ref = bufferId;
  plan.clips.push_back(c);
  SourceStore store(view.sampleRate, ch, "");
  auto compiled = PrepareMix(plan, &store, nullptr);
  if (!compiled.ok()) {
    r.status = Status::Fail(kErrInvalidArgument, compiled.status.errorMessage);
    return r;
  }
  r.value = std::make_shared<MixPcmSource>(compiled.value);
  return r;
}

Result<std::string> RenderMixToBuffer(const CompiledMix& mix, int64_t fromFrame,
                                      int64_t toFrame, const std::string& spoolDir,
                                      std::atomic<bool>* cancel) {
  Result<std::string> r;
  fromFrame = std::max<int64_t>(0, fromFrame);
  if (toFrame < 0 || toFrame > mix.frames) toFrame = mix.frames;
  if (toFrame <= fromFrame) {
    r.status = Status::Fail(kErrMixInvalidPlan, "empty render range");
    return r;
  }
  const std::string dir = spoolDir.empty() ? pa_temp_dir() : spoolDir;
  const std::string path = dir + "/mix_render_" + UuidV4() + ".f32";
  FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    r.status = Status::Fail(kErrSpoolIo, "open render spool");
    return r;
  }
  constexpr int kChunk = 1 << 14;
  std::vector<float> buf(static_cast<size_t>(kChunk) * static_cast<size_t>(mix.channels));
  for (int64_t pos = fromFrame; pos < toFrame; pos += kChunk) {
    if (cancel != nullptr && cancel->load()) {
      std::fclose(f);
      ::unlink(path.c_str());
      r.status = Status::Fail(kErrCancelled, "render");
      return r;
    }
    const int n = static_cast<int>(std::min<int64_t>(kChunk, toFrame - pos));
    RenderMix(mix, pos, n, buf.data());
    const size_t want = static_cast<size_t>(n) * static_cast<size_t>(mix.channels);
    if (std::fwrite(buf.data(), sizeof(float), want, f) != want) {
      std::fclose(f);
      ::unlink(path.c_str());
      r.status = Status::Fail(kErrSpoolIo, "write render spool");
      return r;
    }
  }
  std::fclose(f);
  std::string id;
  std::string code;
  std::string message;
  if (!pa_create_offline_from_f32_file(path, mix.sampleRate, mix.channels, &id, &code,
                                       &message)) {
    ::unlink(path.c_str());
    r.status = Status::Fail(kErrSpoolIo, message.empty() ? code : message);
    return r;
  }
  r.value = id;
  return r;
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
