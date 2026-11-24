#include "mix/AudioMixer.h"

#include <algorithm>
#include <cstdio>
#include <unistd.h>

#include "AudioRegistry.h"
#include "PaOfflineEntry.h"
#include "core/Uuid.h"
#include "mix/MixPlayer.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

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
  auto compiled = std::make_shared<CompiledMix>();
  st = CompileMix(plan, sources, compiled.get());
  if (!st.ok) {
    r.status = st;
    return r;
  }
  r.value = std::move(compiled);
  return r;
}

AudioMixer::AudioMixer(int rate, int channels, const std::string& spoolDir)
    : id_("mix_" + UuidV4()),
      rate_(rate),
      channels_(channels),
      store_(rate, 2, spoolDir),
      engine_(rate, channels) {}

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
  engine_.Publish(compiled.value);
  return Status::Ok();
}

CompiledPtr AudioMixer::plan() const {
  std::lock_guard<std::mutex> lock(mu_);
  return plan_;
}

void AudioMixer::Memory(size_t* ramBytes, size_t* mappedBytes) {
  engine_.Collect();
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
