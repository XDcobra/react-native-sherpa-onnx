#include "preview/LayerSources.h"

#include <chrono>
#include <cstdio>
#include <thread>

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecSelector.h"
#include "preview/DisplayDecoderChoice.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

constexpr int kBindTries = 2500;  // x 200 us

}  // namespace

// --- Render thread ---------------------------------------------------------------

std::vector<compose::SourceUse> LayerSources::Uses(const LoadedComposition& loaded,
                                                   const compose::Composition& comp) {
  // The preview keeps every video source open for the whole composition, the
  // clip's decoder included (the player always opens it).
  std::vector<compose::SourceUse> uses;
  for (int k = 0; k < comp.sourceCount(); ++k) {
    const bool clip = k == 0;
    if (static_cast<size_t>(k) >= loaded.videos.size() || !loaded.videos[k]) continue;
    if (!clip && !comp.UsesVideo(k)) continue;
    compose::SourceUse u;
    u.source = k;
    u.stream = StreamOf(loaded.videos[k]->packets()->track());
    u.first = 0;
    u.past = std::max<int64_t>(1, comp.frameCount());
    uses.push_back(u);
  }
  return uses;
}

Status LayerSources::Check(const LoadedComposition& loaded, const compose::Composition& comp,
                           const std::string& owner) {
  const auto uses = Uses(loaded, comp);
  if (uses.size() <= 1) return Status::Ok();
  compose::DecoderPlan plan;
  // The composition it replaces gives its decoders up when this one opens.
  return compose::DecoderBudget::Instance().Plan(uses, &plan, ReservationKey(owner));
}

std::string LayerSources::ReservationKey(const std::string& owner) { return owner + "#preview"; }

Status LayerSources::HoldClip(const VideoTrackInfo& track, int64_t frames,
                              const std::string& owner) {
  compose::SourceUse u;
  u.source = 0;
  u.stream = StreamOf(track);
  u.first = 0;
  u.past = std::max<int64_t>(1, frames);
  compose::DecoderPlan plan;
  return reservation_.PlanAndHold(ReservationKey(owner), {u}, &plan);
}

Status LayerSources::Open(compose::GpuExportPlatform* platform, const LoadedComposition& loaded,
                          const compose::Composition& comp, const std::string& owner,
                          codec::Policy policy) {
  Close();
  const std::vector<compose::SourceUse> uses = Uses(loaded, comp);
  if (uses.empty()) return Status::Ok();
  compose::DecoderPlan plan;
  // Planned and reserved under one lock (X-7). The clip alone is one decoder
  // that never fails the plan; it is counted all the same.
  Status st = reservation_.PlanAndHold(ReservationKey(owner), uses, &plan);
  if (!st.ok) return st;
  if (uses.size() <= 1) return Status::Ok();
  for (size_t j = 0; j < uses.size(); ++j) {
    const int k = uses[j].source;
    if (k == 0) continue;
    Decoder d;
    d.source = k;
    d.entry = loaded.videos[static_cast<size_t>(k)];
    d.software = plan.tiers[j] == compose::DecodeTier::Software;
    const VideoTrackInfo& track = d.entry->packets()->track();
    d.entry->DropStickySession();
    const auto found = codec::CodecCatalog::Instance().Find(
        codec::Media::Video, codec::Direction::Decode, VideoCodecName(track.codec));
    if (found.empty()) {
      auto opened = platform->OpenDecoder("", track);
      if (!opened.ok()) return opened.status;
      d.dec = std::move(opened.value);
    } else {
      // The composition's sources share the preview's arbiter lease (its owner);
      // the decoder budget decided hardware or software above.
      auto req = MakeDisplayRequest(track, d.software ? codec::Policy::Software : policy, owner);
      req.stream.gpuInput = true;
      auto selected = codec::Select<compose::GpuSourceDecoder>(
          req, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
            codec::Result<std::unique_ptr<compose::GpuSourceDecoder>> o;
            auto opened = platform->OpenDecoder(p.name, track);
            if (!opened.ok()) {
              o.status = codec::Status::Fail(opened.status.errorCode.c_str(),
                                             opened.status.errorMessage);
              return o;
            }
            o.value = std::make_unique<compose::GpuSourceDecoder>(std::move(opened.value));
            return o;
          });
      if (!selected.ok()) {
        Close();
        return Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
      }
      d.dec = std::move(*selected.backend);
      d.lease = std::move(selected.lease);
      d.decision = selected.decision;
    }
    VIDEO_LOGI("video.preview layer source %d decoder=%s path=%s %s", k,
               d.decision.provider.empty() ? "factory" : d.decision.provider.c_str(),
               d.dec.path.c_str(), d.software ? "software" : "hardware");
    decoders_.push_back(std::move(d));
  }
  std::lock_guard<std::mutex> lock(pubMu_);
  published_.clear();
  for (const Decoder& d : decoders_) published_.push_back({d.source, d.entry, d.dec.decoder});
  return Status::Ok();
}

void LayerSources::Close() {
  {
    std::lock_guard<std::mutex> lock(pubMu_);
    published_.clear();
  }
  for (Decoder& d : decoders_) {
    d.bound.reset();
    if (d.dec.decoder) d.dec.decoder->Close();
    d.dec = compose::GpuSourceDecoder();
    d.lease.Reset();
  }
  decoders_.clear();
  reservation_.Reset();
}

std::vector<std::string> LayerSources::openIds() const {
  // From what was published (any thread): the decoders themselves are the render thread's.
  std::lock_guard<std::mutex> lock(pubMu_);
  std::vector<std::string> ids;
  for (const Published& p : published_) ids.push_back(p.entry ? p.entry->id() : "");
  return ids;
}

Status LayerSources::Bind(LayerPart& part, const std::function<void()>& collect) {
  Decoder* d = nullptr;
  for (Decoder& x : decoders_) {
    if (x.source == part.source) d = &x;
  }
  if (d == nullptr) {
    if (part.ahead) part.ahead->Bound();
    return Status::Fail(kErrComposeInternal, "layer source " + std::to_string(part.source) + " not open");
  }
  if (part.reuse) {
    // Its first frame went with an output frame that was not shown.
    if (!d->bound || d->boundFrame != part.frame) {
      return Status::Fail(kErrTryAgain, "layer frame not bound");
    }
    return Status::Ok();
  }
  // A one-image source takes its next frame only once ours is released.
  d->bound.reset();
  d->boundFrame = -1;
  Result<compose::FrameBinding> b;
  for (int tries = 0;; ++tries) {
    b = d->dec.binder(std::move(part.raw));
    if (b.ok() || b.status.errorCode != kErrTryAgain || tries > kBindTries) break;
    if (collect) collect();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  if (part.ahead) part.ahead->Bound();
  part.ahead.reset();
  if (!b.ok()) return b.status;
  d->bound = std::make_shared<compose::FrameBinding>(std::move(b.value));
  d->boundFrame = part.frame;
  return Status::Ok();
}

const compose::FrameBinding* LayerSources::Lookup(int k, int64_t frame) const {
  for (const Decoder& d : decoders_) {
    if (d.source == k) return d.bound && d.boundFrame == frame ? d.bound.get() : nullptr;
  }
  return nullptr;
}

void LayerSources::HoldBindings(compose::InFlightFrames* inflight, compose::FenceValue fence) const {
  for (const Decoder& d : decoders_) {
    if (!d.bound) continue;
    inflight->Hold(fence, d.bound->lease);
    inflight->Hold(fence, d.bound);
  }
}

void LayerSources::ResetBindings() {
  for (Decoder& d : decoders_) {
    d.bound.reset();
    d.boundFrame = -1;
  }
}

std::string LayerSources::Describe() const {
  std::string s;
  for (const Decoder& d : decoders_) {
    char buf[200];
    std::snprintf(buf, sizeof(buf), "%s%d:%s/%s/%s", s.empty() ? "" : ";", d.source,
                  d.decision.provider.empty() ? "factory" : d.decision.provider.c_str(),
                  d.dec.path.c_str(),
                  d.decision.tier == codec::Tier::Software || d.software ? "software" : "hardware");
    s += buf;
  }
  return s;
}

// --- Pump thread -----------------------------------------------------------------

std::vector<LayerSources::Published> LayerSources::published() const {
  std::lock_guard<std::mutex> lock(pubMu_);
  return published_;
}

LayerSources::Ahead* LayerSources::AheadOf(int k) {
  for (Ahead& a : aheads_) {
    if (a.source == k) return &a;
  }
  return nullptr;
}

void LayerSources::Start(const std::vector<Published>& decoders, const compose::Composition& comp,
                         int64_t first) {
  Stop();
  std::vector<std::vector<int64_t>> sequences(decoders.size());
  std::vector<int64_t> lastFrame(decoders.size(), -1);
  std::vector<int64_t> lastOut(decoders.size(), -2);
  std::vector<compose::SourceFrame> vf;
  for (int64_t k = std::max<int64_t>(0, first); k < comp.frameCount(); ++k) {
    compose::OutputFrame of;
    if (!comp.FrameAt(k, &of).ok) break;
    comp.VideoFramesFor(of, &vf);
    for (const compose::SourceFrame& f : vf) {
      for (size_t i = 0; i < decoders.size(); ++i) {
        if (decoders[i].source != f.source) continue;
        // A frame shown by consecutive output frames is decoded once.
        if (lastFrame[i] != f.frame || lastOut[i] + 1 != k) sequences[i].push_back(f.frame);
        lastFrame[i] = f.frame;
        lastOut[i] = k;
      }
    }
  }
  for (size_t i = 0; i < decoders.size(); ++i) {
    Ahead a;
    a.source = decoders[i].source;
    if (!sequences[i].empty() && decoders[i].decoder && decoders[i].entry) {
      a.ahead = std::make_shared<compose::DecodeAhead>(
          decoders[i].entry->packets(), decoders[i].entry->timeline(), decoders[i].decoder,
          std::move(sequences[i]), 0);
      a.ahead->Start();
    }
    aheads_.push_back(std::move(a));
  }
}

void LayerSources::Stop() {
  for (Ahead& a : aheads_) {
    if (a.hasCarry) {
      a.carry = DecodedRawFrame();
      a.hasCarry = false;
      if (a.ahead) a.ahead->Bound();
    }
    if (a.ahead) a.ahead->Stop();
  }
  aheads_.clear();
}

bool LayerSources::Pull(const compose::Composition& comp, const compose::OutputFrame& of,
                        std::vector<LayerPart>* parts, Status* fail) {
  parts->clear();
  std::vector<compose::SourceFrame> vf;
  comp.VideoFramesFor(of, &vf);
  // All or none: what is taken waits in `carry` until every source has its frame.
  for (const compose::SourceFrame& sf : vf) {
    if (sf.source == 0) continue;
    Ahead* a = AheadOf(sf.source);
    if (a == nullptr || !a->ahead) {
      *fail = Status::Fail(kErrComposeInternal,
                           "composition source " + std::to_string(sf.source) + " has no decoder");
      return false;
    }
    if (a->hasCarry && a->carryFrame == sf.frame) continue;
    if (!a->hasCarry && a->lastTaken == sf.frame && a->lastTakenOut + 1 == of.index) continue;
    if (a->hasCarry) {
      a->carry = DecodedRawFrame();
      a->hasCarry = false;
      a->ahead->Bound();
    }
    int64_t pres = -1;
    DecodedRawFrame f;
    Status st = a->ahead->Take(&pres, &f, 0);
    if (!st.ok) {
      if (a->ahead->failedAt() >= 0) *fail = st;
      return false;
    }
    if (pres != sf.frame) {
      a->ahead->Bound();
      *fail = Status::Fail(kErrDecodeFailed, "layer decode out of order: frame " +
                                                 std::to_string(pres) + " for " +
                                                 std::to_string(sf.frame));
      return false;
    }
    a->hasCarry = true;
    a->carryFrame = pres;
    a->carry = std::move(f);
  }
  for (const compose::SourceFrame& sf : vf) {
    if (sf.source == 0) continue;
    Ahead* a = AheadOf(sf.source);
    LayerPart p;
    p.source = sf.source;
    p.frame = sf.frame;
    if (a->hasCarry && a->carryFrame == sf.frame) {
      p.raw = std::move(a->carry);
      p.ahead = a->ahead;
      a->hasCarry = false;
    } else {
      p.reuse = true;
    }
    a->lastTaken = sf.frame;
    a->lastTakenOut = of.index;
    parts->push_back(std::move(p));
  }
  return true;
}

void LayerSources::Drop(std::vector<LayerPart>* parts,
                        const std::vector<std::vector<LayerPart>*>& later) {
  for (LayerPart& p : *parts) {
    if (p.reuse || !p.ahead) continue;
    bool handed = false;
    for (auto* next : later) {
      for (LayerPart& q : *next) {
        if (q.source == p.source && q.frame == p.frame && q.reuse) {
          q.reuse = false;
          q.raw = std::move(p.raw);
          q.ahead = std::move(p.ahead);
          handed = true;
          break;
        }
        if (q.source == p.source) break;  // that source moved on
      }
      if (handed) break;
    }
    if (handed) continue;
    Ahead* a = AheadOf(p.source);
    if (a != nullptr && a->ahead == p.ahead && !a->hasCarry && a->lastTaken == p.frame) {
      // The next output frame may show it again: it waits for that pull.
      a->hasCarry = true;
      a->carryFrame = p.frame;
      a->carry = std::move(p.raw);
      a->lastTaken = -1;
      p.ahead.reset();
      continue;
    }
    p.raw = DecodedRawFrame();
    p.ahead->Bound();
    p.ahead.reset();
  }
  parts->clear();
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
