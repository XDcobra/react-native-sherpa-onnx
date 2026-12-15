#include "encode/GpuExportVideo.h"

#ifdef HAVE_FFMPEG

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "compose/CanvasFormat.h"
#include "compose/CompositionDescription.h"
#include "compose/DecodeAhead.h"
#include "compose/EncodePipeline.h"
#include "compose/GpuDecodeSession.h"
#include "compose/GpuExportPlatform.h"
#include "compose/Renderer.h"
#include "compose/SceneBuilder.h"
#include "decode/DecoderBackend.h"
#include "encode/CompositionSources.h"
#include "encode/EncoderConfigWait.h"
#include "encode/EncoderInputMode.h"
#include "encode/ExportGate.h"
#include "encode/ExportMux.h"
#include "encode/HdrExportSupport.h"
#include "encode/OverlayCompositor.h"
#include "compose/text/TextStage.h"
#include "VideoRegistry.h"
#include "compose/StillReadback.h"
#include "image/ImageRegistry.h"

namespace sherpa_onnx {
namespace video {

namespace {

using compose::Composition;
using compose::CompositionInput;
using compose::DecodeAhead;
using compose::EncodePipeline;
using compose::FrameBinding;
using compose::GpuDevice;
using compose::GpuExportPlatform;
using compose::GpuSourceDecoder;
using compose::OutputColor;
using compose::OutputFrame;
using compose::MainInput;
using compose::OutputSink;
using compose::OverlayTextures;
using compose::SetOutputColour;
using compose::UploadOverlays;
using compose::Renderer;
using compose::SurfaceOutputPlan;

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool Cancelled(std::atomic<bool>* flag) { return flag != nullptr && flag->load(); }

/** Errors after which another decoder may decode the stream (as `TryMidstreamSoftwareFallback`). */
bool IsDecoderFailure(const Status& st) {
  return st.errorCode == kErrDecodeFailed || st.errorCode == kErrCodecUnsupported ||
         st.errorCode == kErrDecoderUnavailable;
}

codec::Request DecodeRequest(const std::string& owner, const VideoTrackInfo& track,
                             codec::Policy policy) {
  codec::Request req;
  req.media = codec::Media::Video;
  req.dir = codec::Direction::Decode;
  req.use = codec::Use::Cpu;
  req.stream.codec = VideoCodecName(track.codec);
  req.stream.width = track.codedWidth;
  req.stream.height = track.codedHeight;
  req.stream.bitDepth = track.bitDepth > 0 ? track.bitDepth : 8;
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    req.stream.fps =
        static_cast<double>(track.nominalFps.num) / static_cast<double>(track.nominalFps.den);
  }
  // The GPU input takes what a decoder really decodes (HEVC Main10 into a
  // SurfaceTexture or an x420 pixel buffer), not the CPU sink's 8 bits.
  req.stream.gpuInput = true;
  req.policy = policy;
  req.ownerKey = owner;
  return req;
}

/**
 * The frames of one video source of a GPU job, decoded ahead and bound on the
 * export thread. Picks the decoder with the codec selector (a GPU-input
 * request), opens it in its GPU output mode through the platform, and runs it
 * on a `DecodeAhead` over the source's frames in output order. A hardware
 * decoder that fails midstream hands over once to the software decoder from
 * the frame it failed at, as the CPU path's entry does
 * (`VideoEntry::TryMidstreamSoftwareFallback`).
 */
class GpuFrameSource {
 public:
  GpuFrameSource(std::shared_ptr<VideoEntry> entry, std::string owner,
                 std::optional<codec::Policy> decodePolicy, GpuExportPlatform* platform,
                 std::vector<int64_t> sequence, const std::atomic<bool>* cancel = nullptr)
      : entry_(std::move(entry)),
        owner_(std::move(owner)),
        decodePolicy_(decodePolicy),
        platform_(platform),
        sequence_(std::move(sequence)),
        cancel_(cancel) {}
  ~GpuFrameSource() { Close(); }

  /** `softwareOnly`: the decoder budget gave this source a software decoder (E24). */
  Status Open(bool softwareOnly = false) {
    // The export decodes with a decoder of its own; a CPU session the buffer
    // still holds (frame iteration, a still) would keep the only decoder slot.
    entry_->DropStickySession();
    const auto policy = softwareOnly ? codec::Policy::Software
                                     : codec::CodecRuntime::Instance().ResolveVideo(
                                           codec::Use::Cpu, decodePolicy_, entry_->decodePolicy());
    return OpenWith(policy, 0);
  }

  ColorRange firstRange() const { return firstRange_; }
  const codec::Decision& decision() const { return decision_; }
  const std::string& path() const { return dec_.path; }
  /** The hardware decoder gave up midstream and the software decoder took over. */
  bool fellBack() const { return fallbackUsed_; }

  /**
   * The frame for output position `index` (its presentation index `pres`),
   * bound for the renderer. While a one-image source (a SurfaceTexture) still
   * has its previous frame in flight, the pipeline is polled until the GPU
   * released it.
   */
  Result<std::shared_ptr<FrameBinding>> Next(int64_t pres, EncodePipeline* pipe,
                                             std::vector<EncodedPacket>* out) {
    Result<std::shared_ptr<FrameBinding>> r;
    DecodedRawFrame raw;
    int64_t got = -1;
    if (Cancelled()) {
      r.status = Status::Fail(kErrCancelled, "export");
      return r;
    }
    for (;;) {
      Status st = ahead_->Take(&got, &raw, kTakeTimeoutUs);
      if (st.ok) break;
      const int64_t at = ahead_->failedAt();
      if (at >= 0 && IsDecoderFailure(st) && CanFallBack(st)) {
        VIDEO_LOGW("video.export decoder %s failed at frame %lld (%s): software decoder from there",
                   decision_.provider.c_str(), static_cast<long long>(sequence_[at]),
                   st.errorMessage.c_str());
        // Frames already bound sample the hardware decoder's images (a
        // SurfaceTexture, a pixel buffer): the GPU is done with them before
        // that decoder closes.
        if (pipe != nullptr) {
          Status idle = pipe->WaitIdle(out);
          if (!idle.ok) {
            r.status = idle;
            return r;
          }
        }
        st = OpenWith(codec::Policy::Software, static_cast<size_t>(at));
        if (!st.ok) {
          r.status = st;
          return r;
        }
        continue;
      }
      r.status = st;
      return r;
    }
    if (got != pres) {
      r.status = Status::Fail(kErrDecodeFailed, "decode-ahead out of order: frame " +
                                                    std::to_string(got) + " for " +
                                                    std::to_string(pres));
      return r;
    }
    const double t0 = NowMs();
    for (int tries = 0;; ++tries) {
      auto b = dec_.binder(std::move(raw));
      if (b.ok()) {
        bindMs_ += NowMs() - t0;
        ahead_->Bound();
        r.value = std::make_shared<FrameBinding>(std::move(b.value));
        return r;
      }
      if (b.status.errorCode != kErrTryAgain || tries > kBindTries) {
        ahead_->Bound();
        // A binder that stays busy is a GPU that does not finish: the internal TRY_AGAIN
        // never reaches a caller.
        r.status = b.status.errorCode == kErrTryAgain
                       ? Status::Fail(kErrGpuUnavailable,
                                      "the decoder frame stayed busy on the GPU: " +
                                          b.status.errorMessage)
                       : b.status;
        return r;
      }
      // The binder left `raw` as it was: its previous image is still being read.
      if (Cancelled()) {
        ahead_->Bound();
        r.status = Status::Fail(kErrCancelled, "export");
        return r;
      }
      if (pipe != nullptr) {
        Status p = pipe->Poll(out);
        if (!p.ok) {
          r.status = p;
          return r;
        }
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  }

  void Close() {
    Retire();
    if (dec_.decoder) {
      dec_.decoder->Close();
    }
    dec_ = GpuSourceDecoder();
    lease_.Reset();
  }

  int64_t decoded() const { return decoded_ + (ahead_ ? ahead_->decoded() : 0); }
  int64_t starved() const { return starved_ + (ahead_ ? ahead_->starved() : 0); }
  double bindMs() const { return bindMs_; }
  int seeks() const { return seeks_ + (ahead_ ? ahead_->seeks() : 0); }

 private:
  static constexpr int64_t kTakeTimeoutUs = 10'000'000;
  static constexpr int kBindTries = 25'000;  // x 200 us

  bool Cancelled() const { return cancel_ != nullptr && cancel_->load(); }

  bool CanFallBack(const Status& cause) {
    if (fallbackUsed_ || decision_.tier == codec::Tier::Software) {
      return false;
    }
    return entry_->TryMidstreamSoftwareFallback(&cause);
  }

  /** Stops the decode-ahead, keeping its counts. */
  void Retire() {
    if (ahead_) {
      ahead_->Stop();
      decoded_ += ahead_->decoded();
      seeks_ += ahead_->seeks();
      starved_ += ahead_->starved();
      ahead_.reset();
    }
  }

  Status OpenWith(codec::Policy policy, size_t start) {
    Retire();
    if (dec_.decoder) {
      dec_.decoder->Close();
    }
    dec_ = GpuSourceDecoder();
    lease_.Reset();
    if (start > 0) fallbackUsed_ = true;
    const VideoTrackInfo track = entry_->packets()->track();
    const auto found = codec::CodecCatalog::Instance().Find(
        codec::Media::Video, codec::Direction::Decode, VideoCodecName(track.codec));
    if (found.empty()) {
      // No catalog rows (host tests with a bare factory): the registered decoder.
      auto opened = platform_->OpenDecoder("", track);
      if (!opened.ok()) return opened.status;
      dec_ = std::move(opened.value);
      decision_ = codec::Decision();
    } else {
      auto req = DecodeRequest(owner_, track, policy);
      auto selected = codec::Select<GpuSourceDecoder>(
          req, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
            codec::Result<std::unique_ptr<GpuSourceDecoder>> o;
            auto opened = platform_->OpenDecoder(p.name, track);
            if (!opened.ok()) {
              o.status = codec::Status::Fail(opened.status.errorCode.c_str(),
                                             opened.status.errorMessage);
              return o;
            }
            o.value = std::make_unique<GpuSourceDecoder>(std::move(opened.value));
            return o;
          });
      if (!selected.ok()) {
        Status fail = Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
        fail.codecReason = codec::ReasonName(selected.decision.fallbackReason);
        fail.codecTier = codec::TierName(selected.decision.tier);
        decision_ = selected.decision;
        return fail;
      }
      dec_ = std::move(*selected.backend);
      lease_ = std::move(selected.lease);
      decision_ = selected.decision;
    }
    if (start == 0) firstRange_ = dec_.range;
    VIDEO_LOGI("video.export decode %s path=%s range=%s from=%zu",
               decision_.provider.empty() ? "factory" : decision_.provider.c_str(),
               dec_.path.c_str(), dec_.range == ColorRange::Full ? "full" : "limited", start);
    DecodeAhead::Options aheadOptions;
    aheadOptions.cancel = cancel_;
    ahead_ = std::make_unique<DecodeAhead>(entry_->packets(), entry_->timeline(), dec_.decoder,
                                           sequence_, start, aheadOptions);
    ahead_->Start();
    return Status::Ok();
  }

  std::shared_ptr<VideoEntry> entry_;
  std::string owner_;
  std::optional<codec::Policy> decodePolicy_;
  GpuExportPlatform* platform_;
  std::vector<int64_t> sequence_;
  GpuSourceDecoder dec_;
  codec::Lease lease_;
  codec::Decision decision_;
  std::unique_ptr<DecodeAhead> ahead_;
  ColorRange firstRange_ = ColorRange::Limited;
  bool fallbackUsed_ = false;
  const std::atomic<bool>* cancel_ = nullptr;
  double bindMs_ = 0;
  int64_t decoded_ = 0;
  int seeks_ = 0;
  int64_t starved_ = 0;
};

/**
 * E24: the decoded frames of every video source of a composition, for a list
 * of output frames bound in order (the export: all of them; a still: one;
 * thumbnails: the asked ones). One `GpuFrameSource` per source over the frames
 * it shows (a frame shown by consecutive output frames is decoded once and
 * bound again), opened `leadFrames` positions before its first use and closed
 * `kRetireAfter` positions after its last (the frames it gave are then done on
 * the GPU), so sources that follow each other share the device's decoders.
 * With more than one video source the sources share one arbiter owner and the
 * decoder budget decides which are hardware; a single clip decodes as before.
 */
class SourceFrameSet {
 public:
  struct Bound {
    std::map<int, std::shared_ptr<FrameBinding>> frames;
    /** The presentation index each binding holds (a draw gets its frame only when they match). */
    std::map<int, int64_t> frameIndex;
    std::vector<std::shared_ptr<void>> leases;
    compose::FrameLookup Lookup() const {
      return [this](const compose::Draw& d) -> const FrameBinding* {
        auto it = frames.find(d.source.sourceIndex);
        if (it == frames.end()) return nullptr;
        auto fi = frameIndex.find(d.source.sourceIndex);
        if (fi != frameIndex.end() && fi->second != d.source.frameIndex) return nullptr;
        return it->second.get();
      };
    }
  };

  SourceFrameSet(GpuExportPlatform* platform, const LoadedComposition& loaded, std::string owner,
                 std::optional<codec::Policy> decodePolicy, int64_t leadPositions)
      : platform_(platform),
        loaded_(loaded),
        owner_(std::move(owner)),
        decodePolicy_(decodePolicy),
        lead_(leadPositions),
        retireAfter_(leadPositions > 0 ? kRetireAfter : 0) {}
  ~SourceFrameSet() { Close(); }

  /** The job's cancel flag: its decoders stop waiting when it is set. */
  void SetCancel(const std::atomic<bool>* cancel) { cancel_ = cancel; }

  /** Which frames of which sources `frames` (in binding order) need; plans the decoders. */
  Status Prepare(const Composition& comp, const std::vector<OutputFrame>& frames) {
    states_.clear();
    states_.resize(loaded_.sourceCount());
    needs_.assign(frames.size(), {});
    std::vector<compose::SourceFrame> vf;
    for (size_t i = 0; i < frames.size(); ++i) {
      comp.VideoFramesFor(frames[i], &vf);
      for (const compose::SourceFrame& f : vf) {
        if (f.source < 0 || static_cast<size_t>(f.source) >= states_.size() ||
            !loaded_.videos[static_cast<size_t>(f.source)]) {
          return Status::Fail(kErrInvalidArgument, "composition frame of an unknown video source");
        }
        State& s = states_[static_cast<size_t>(f.source)];
        if (s.sequence.empty() || s.sequence.back() != f.frame || s.lastPos + 1 != i) {
          s.sequence.push_back(f.frame);
        }
        if (s.firstPos < 0) s.firstPos = static_cast<int64_t>(i);
        s.lastPos = static_cast<int64_t>(i);
        needs_[i].push_back({f.source, f.frame});
      }
    }
    multi_ = loaded_.hasLayersOrSources();
    // Every job counts in the decoder budget while it runs (X-7): a clip alone
    // is one decoder that never fails the plan, but compositions planned
    // meanwhile see it.
    static std::atomic<uint64_t> jobs{0};
    const std::string reservationKey = owner_ + "#" + std::to_string(++jobs);
    if (!multi_) {
      std::vector<compose::SourceUse> uses;
      for (size_t k = 0; k < states_.size(); ++k) {
        if (states_[k].firstPos < 0) continue;
        compose::SourceUse u;
        u.source = static_cast<int>(k);
        u.stream = StreamOf(loaded_.videos[k]->packets()->track());
        u.first = std::max<int64_t>(0, states_[k].firstPos - lead_);
        u.past = states_[k].lastPos + 1;
        uses.push_back(u);
      }
      if (uses.size() == 1) {
        Status st = reservation_.PlanAndHold(reservationKey, uses, &plan_);
        if (!st.ok) return st;
      }
    }
    if (multi_) {
      std::vector<compose::SourceUse> uses;
      auto plan = [&](int64_t lead) {
        uses.clear();
        for (size_t k = 0; k < states_.size(); ++k) {
          if (states_[k].firstPos < 0) continue;
          compose::SourceUse u;
          u.source = static_cast<int>(k);
          u.stream = StreamOf(loaded_.videos[k]->packets()->track());
          u.first = std::max<int64_t>(0, states_[k].firstPos - lead);
          // Open until the GPU is done with its last frame (`kRetireAfter`).
          u.past = states_[k].lastPos + 1 + (lead > 0 ? kRetireAfter : 0);
          uses.push_back(u);
        }
        // Planned and reserved under one lock (X-7).
        return reservation_.PlanAndHold(reservationKey, uses, &plan_);
      };
      Status st = plan(lead_);
      if (!st.ok && lead_ > 0 && st.errorCode == kErrDecoderBudget) {
        // Opened ahead the sources do not fit: each at its first frame then
        // (a short wait at the seam), closed right after its last.
        Status again = plan(0);
        if (again.ok) {
          lead_ = 0;
          retireAfter_ = 0;
          st = again;
        }
      }
      if (!st.ok) return st;
      for (size_t j = 0; j < uses.size(); ++j) {
        states_[static_cast<size_t>(uses[j].source)].software =
            plan_.tiers[j] == compose::DecodeTier::Software;
      }
    }
    return Status::Ok();
  }

  /** Opens the sources the first positions need (so the first range is known before the encoder). */
  Status OpenAhead(size_t position) {
    for (size_t k = 0; k < states_.size(); ++k) {
      State& s = states_[k];
      if (s.firstPos < 0 || s.source || s.done) continue;
      if (s.firstPos - lead_ > static_cast<int64_t>(position)) continue;
      // Several sources share the composition's arbiter lease (its owner).
      s.source = std::make_unique<GpuFrameSource>(loaded_.videos[k], owner_, decodePolicy_,
                                                  platform_, s.sequence, cancel_);
      Status st = s.source->Open(s.software);
      if (!st.ok) {
        decision_ = s.source->decision();
        return st;
      }
      if (!opened_) {
        opened_ = true;
        firstSource_ = static_cast<int>(k);
        decision_ = s.source->decision();
        path_ = s.source->path();
        firstRange_ = s.source->firstRange();
      }
      ++openedCount_;
      VIDEO_LOGI("video.export source %zu opened at position %zu (%s, %s)", k, position,
                 s.software ? "software" : "hardware", s.source->path().c_str());
    }
    return Status::Ok();
  }

  /** The frames of position `i`, bound; closes the sources it is done with. */
  Status Bind(size_t i, EncodePipeline* pipe, std::vector<EncodedPacket>* out, Bound* bound) {
    bound->frames.clear();
    bound->frameIndex.clear();
    bound->leases.clear();
    // A source that ended goes before the next one opens (the plan freed its
    // decoder at this position). Opened at their first frame (`retireAfter_` 0:
    // thumbnails, stills, a tight budget) the GPU finished what it gave first
    // (the pipeline drained); opened ahead, `kRetireAfter` positions went by.
    for (State& s : states_) {
      if (!s.source || s.lastPos + retireAfter_ >= static_cast<int64_t>(i)) continue;
      s.current.reset();
      if (retireAfter_ == 0 && pipe != nullptr) {
        Status d = pipe->WaitIdle(out);
        if (!d.ok) return d;
      }
      Retire(&s);
    }
    Status st = OpenAhead(i);
    if (!st.ok) return st;
    for (const auto& need : needs_[i]) {
      State& s = states_[static_cast<size_t>(need.first)];
      if (!s.source) return Status::Fail(kErrComposeInternal, "composition source not open");
      if (!s.current || s.currentFrame != need.second || s.currentPos + 1 != static_cast<int64_t>(i)) {
        // A one-image source (a SurfaceTexture) takes its next frame only once
        // the previous one is released: drop ours first.
        s.current.reset();
        auto b = s.source->Next(need.second, pipe, out);
        if (!b.ok()) return b.status;
        s.current = std::move(b.value);
        s.currentFrame = need.second;
      }
      s.currentPos = static_cast<int64_t>(i);
      bound->frames[need.first] = s.current;
      bound->frameIndex[need.first] = s.currentFrame;
      bound->leases.push_back(s.current->lease);
      bound->leases.push_back(s.current);
      NoteFallback(static_cast<size_t>(need.first));
    }
    return Status::Ok();
  }

  void Close() {
    for (State& s : states_) {
      s.current.reset();
      Retire(&s);
    }
    reservation_.Reset();
  }

  bool opened() const { return opened_; }
  ColorRange firstRange() const { return firstRange_; }
  const codec::Decision& decision() const { return decision_; }
  const std::string& path() const { return path_; }
  int peakDecoders() const { return multi_ ? plan_.peakDecoders : (opened_ ? 1 : 0); }
  int opened_count() const { return openedCount_; }
  int64_t decoded() const { return Sum([](const GpuFrameSource& s) { return s.decoded(); }, decoded_); }
  int64_t starved() const { return Sum([](const GpuFrameSource& s) { return s.starved(); }, starved_); }
  double bindMs() const {
    double v = bindMs_;
    for (const State& s : states_) v += s.source ? s.source->bindMs() : 0;
    return v;
  }
  int seeks() const {
    return static_cast<int>(Sum([](const GpuFrameSource& s) { return s.seeks(); }, seeks_));
  }
  std::string Stats() const {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "bind %.1f ms, %d decoder(s)", bindMs(), openedCount_);
    return buf;
  }

 private:
  /** Positions after its last use until a source closes (its frames are done on the GPU). */
  static constexpr int64_t kRetireAfter = 8;

  struct State {
    std::vector<int64_t> sequence;
    int64_t firstPos = -1;
    int64_t lastPos = -1;
    bool software = false;
    bool done = false;
    std::unique_ptr<GpuFrameSource> source;
    std::shared_ptr<FrameBinding> current;
    int64_t currentFrame = -1;
    int64_t currentPos = -2;
  };

  template <class F>
  int64_t Sum(F f, int64_t retired) const {
    int64_t v = retired;
    for (const State& s : states_) v += s.source ? static_cast<int64_t>(f(*s.source)) : 0;
    return v;
  }

  /** The first source fell back to the software decoder: the decision and path are its now. */
  void NoteFallback(size_t k) {
    State& s = states_[k];
    if (static_cast<int>(k) != firstSource_ || !s.source || !s.source->fellBack()) return;
    decision_ = s.source->decision();
    path_ = s.source->path();
  }

  void Retire(State* s) {
    if (!s->source) return;
    NoteFallback(static_cast<size_t>(s - states_.data()));
    s->source->Close();
    decoded_ += s->source->decoded();
    starved_ += s->source->starved();
    seeks_ += s->source->seeks();
    bindMs_ += s->source->bindMs();
    s->source.reset();
    s->done = true;
  }

  GpuExportPlatform* platform_;
  const LoadedComposition& loaded_;
  std::string owner_;
  std::optional<codec::Policy> decodePolicy_;
  int64_t lead_;
  const std::atomic<bool>* cancel_ = nullptr;
  /** Positions after its last use until a source closes (0: at once, the pipeline drained). */
  int64_t retireAfter_;
  std::vector<State> states_;
  std::vector<std::vector<std::pair<int, int64_t>>> needs_;
  bool multi_ = false;
  compose::DecoderPlan plan_;
  compose::DecoderReservation reservation_;
  bool opened_ = false;
  /** The source whose decoder the report names (the first one opened). */
  int firstSource_ = -1;
  int openedCount_ = 0;
  ColorRange firstRange_ = ColorRange::Limited;
  codec::Decision decision_;
  std::string path_;
  int64_t decoded_ = 0;
  int64_t starved_ = 0;
  int64_t seeks_ = 0;
  double bindMs_ = 0;
};

/** What one encoder candidate was opened with. */
struct EncoderPick {
  EncoderInputChoice choice;
  SurfaceOutputPlan plan;
  VideoTrackInfo track;
};

/**
 * E25: an RPU (HEVC NAL unit type 62) in the first packets: the encoder wrote
 * Dolby Vision. Packets are length-prefixed (4) or Annex-B.
 */
bool HevcPacketsHaveDolbyVisionRpu(const std::vector<EncodedPacket>& packets) {
  for (const EncodedPacket& p : packets) {
    const std::vector<uint8_t>& d = p.payload;
    if (d.size() >= 4 && d[0] == 0 && d[1] == 0 && (d[2] == 1 || (d[2] == 0 && d[3] == 1))) {
      for (size_t i = 0; i + 3 < d.size(); ++i) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && ((d[i + 3] >> 1) & 0x3f) == 62) {
          return true;
        }
      }
      continue;
    }
    size_t i = 0;
    while (i + 4 < d.size()) {
      const uint32_t len = (uint32_t(d[i]) << 24) | (uint32_t(d[i + 1]) << 16) |
                           (uint32_t(d[i + 2]) << 8) | d[i + 3];
      i += 4;
      if (len == 0 || len > d.size() - i) break;
      if (((d[i] >> 1) & 0x3f) == 62) return true;
      i += len;
    }
  }
  return false;
}

/** Dolby Vision level of a picture size and rate (Dolby's level table, by pixel rate). */
int DolbyVisionLevel(int w, int h, int fps) {
  const double rate = static_cast<double>(w) * h * std::max(fps, 1);
  const double levels[] = {1280.0 * 720 * 24,  1280.0 * 720 * 30,  1920.0 * 1080 * 24,
                           1920.0 * 1080 * 30, 1920.0 * 1080 * 60, 3840.0 * 2160 * 24,
                           3840.0 * 2160 * 30, 3840.0 * 2160 * 48, 3840.0 * 2160 * 60};
  for (int i = 0; i < 9; ++i) {
    if (rate <= levels[i] * 1.001) return i + 1;
  }
  return 10;
}

/** Every output frame of `comp`, in output order. */
Status AllFrames(const Composition& comp, std::vector<OutputFrame>* frames) {
  frames->clear();
  frames->reserve(static_cast<size_t>(comp.frameCount()));
  for (int64_t k = 0; k < comp.frameCount(); ++k) {
    OutputFrame f;
    auto st = comp.FrameAt(k, &f);
    if (!st.ok) return st;
    frames->push_back(f);
  }
  return Status::Ok();
}

}  // namespace

namespace {

/** One attempt of the export; `RunGpuExportVideo` starts over once after a pause broke it. */
Status RunGpuExportOnce(const GpuExportJob& job) {
  VideoExportOptions& opts = *job.opts;
  const ExportPlan& plan = *job.plan;
  const auto& entry = job.entry;
  const VideoTrackInfo& srcTrack = entry->packets()->track();

  // The device lives longest: everything below releases into it.
  auto created = compose::CreateGpuExportPlatform();
  if (!created.ok()) {
    return created.status;
  }
  std::unique_ptr<GpuExportPlatform> platform = std::move(created.value);
  GpuDevice* device = platform->device();
  Renderer renderer(device);
  compose::text::TextStage texts;
  opts.report.renderer = platform->description();
  const double setup0 = NowMs();

  // The composition: which frame (or blank) every output frame shows.
  CompositionInput in;
  int outW = 0;
  int outH = 0;
  {
    auto st = MainInput(entry, plan, job.fps, opts.maxSide, opts.framing, &in, &outW, &outH);
    if (!st.ok) return st;
  }
  const LoadedComposition& loaded = *job.loaded;
  // E24: the sources' images go on the device once; their videos get decoders below.
  SourceTextures sourceTextures;
  sourceTextures.device = device;
  {
    auto st = AddLoadedSources(loaded, outW, outH, &sourceTextures, &in);
    if (!st.ok) return st;
  }
  std::vector<OutputFrame> outFrames;
  // One decoder per video source, opened a second ahead of its first frame.
  SourceFrameSet source(platform.get(), loaded, "export:" + job.bufferId, opts.decodePolicy,
                        job.fps);
  source.SetCancel(job.cancel);
  {
    auto probe = Composition::Prepare(in);
    if (!probe.ok()) return probe.status;
    auto st = AllFrames(probe.value, &outFrames);
    if (!st.ok) return st;
    st = source.Prepare(probe.value, outFrames);
    if (!st.ok) return st;
  }
  if (Cancelled(job.cancel)) return Status::Fail(kErrCancelled, "export");

  // The decoders first: the output range is the range the first decoder
  // delivers (as on the CPU path), known before the encoder is configured.
  {
    auto st = source.OpenAhead(0);
    opts.decoderDecision = source.decision();
    if (!st.ok) {
      return st;
    }
    opts.report.decodePath = source.path();
  }
  if (Cancelled(job.cancel)) return Status::Fail(kErrCancelled, "export");
  const ColorRange pixelRange = source.opened() ? source.firstRange() : srcTrack.range;
  // E25: SDR (tone mapped where the clip is HDR) or keep-HDR (10-bit HLG / PQ).
  const compose::ColourSpec& colour = loaded.spec.colour;
  bool keptHdr = false;
  const OutputColor declared = SetOutputColour(srcTrack, pixelRange, colour.request, &in, &keptHdr);
  const int outBits = declared.bitDepth;
  if (keptHdr && opts.codec != VideoCodec::Hevc) {
    return Status::Fail(kErrInvalidArgument,
                        "dynamicRange 'keepHdr' needs codec 'hevc' (HEVC Main10)");
  }
  const bool dvRegenerate = colour.dolbyVision == compose::DolbyVisionMode::Regenerate;
  if (dvRegenerate && (!keptHdr || declared.transfer != compose::h273::kTransferHlg)) {
    return Status::Fail(kErrInvalidArgument,
                        "dolbyVision 'regenerate' needs dynamicRange 'keepHdr' with HLG output");
  }
  compose::LutTextures luts(device);
  {
    auto st = ApplyLoadedColour(loaded, &luts, &in);
    if (!st.ok) return st;
  }
  opts.report.dynamicRange = keptHdr ? (declared.transfer == compose::h273::kTransferPq ? "pq" : "hlg")
                                     : "sdr";

  // E3 overlays: decoded, premultiplied, uploaded once.
  OverlayTextures overlayTextures;
  overlayTextures.device = device;
  {
    auto st = UploadOverlays(opts.overlays, outW, outH, &overlayTextures, &in);
    if (!st.ok) return st;
  }
  {
    auto st = texts.Prepare(opts.textsJson, platform.get(), &in);
    if (!st.ok) return st;
  }
  auto prepared = Composition::Prepare(in);
  if (!prepared.ok()) {
    return prepared.status;
  }
  const Composition comp = std::move(prepared.value);
  texts.Attach(comp, device, &renderer);

  // The encoder: each candidate the selector tries gets its input chosen (and
  // a Surface encoder its colour measured) before it is configured.
  VideoTrackInfo encTrack = srcTrack;
  encTrack.codec = opts.codec;
  encTrack.codedWidth = outW;
  encTrack.codedHeight = outH;
  encTrack.displayWidth = outW;
  encTrack.displayHeight = outH;
  encTrack.nominalFps = {comp.fps(), 1};
  encTrack.transform = {};
  encTrack.bitDepth = outBits;
  encTrack.hdr = keptHdr ? compose::OutputHdrMetadata(srcTrack, declared) : HdrStaticInfo{};
  encTrack.dolbyVision = {};
  if (dvRegenerate) {
    // Asks the encoder for Dolby Vision 8.4 (VideoToolbox: per-frame metadata
    // from the picture, RPU NAL units); checked on its first packets below.
    encTrack.dolbyVision.profile = 8;
    encTrack.dolbyVision.compatibility = 4;
  }
  encTrack.log = StreamLogCurve::None;
  encTrack.color = declared.tag;
  codec::Request creq;
  creq.media = codec::Media::Video;
  creq.dir = codec::Direction::Encode;
  creq.use = codec::Use::Export;
  creq.stream.codec = VideoCodecName(opts.codec);
  creq.stream.width = outW;
  creq.stream.height = outH;
  creq.stream.fps = static_cast<double>(comp.fps());
  creq.policy = codec::CodecRuntime::Instance().ResolveVideo(codec::Use::Export,
                                                             opts.encodePolicy, std::nullopt);
  creq.ownerKey = std::string("export:") + job.bufferId;
  std::map<std::string, EncoderPick> picks;
  // E25: why each candidate did not open (the keep-HDR refusal names them all).
  std::string refusals;
  auto selected = codec::Select<EncoderBackend>(
      creq, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
        codec::Result<std::unique_ptr<EncoderBackend>> opened;
        EncoderPick pick;
        pick.track = encTrack;
        pick.plan.output = declared;
        pick.plan.compensation.m = compose::Identity3();
        pick.plan.trusted = true;
        if (outBits == 10 && WroteEightBitForTenBit(p.name)) {
          const std::string why =
              p.name + ": wrote an 8-bit stream for a 10-bit output in an earlier export";
          refusals += (refusals.empty() ? "" : "; ") + why;
          opened.status = codec::Status::Fail(kErrHdrExportUnsupported, why);
          return opened;
        }
        EncoderInputQuery q = EncoderInputQueryFor(p, opts.codec, outBits);
        q.hlgOutput = encTrack.color.transfer == compose::h273::kTransferHlg;
        const EncoderInputChoice pre = ChooseEncoderInput(q);
        if (pre.status.ok && pre.mode == EncoderInput::Surface && outBits == 8) {
          pick.plan = platform->PlanSurfaceOutput(p.name, opts.codec, declared);
          if (!pick.plan.trusted) {
            // The codec's own conversion could not be measured: our matrix
            // through NV12 buffers instead of whatever it does with RGB.
            q.surfaceUntrusted = true;
            pick.plan.output = declared;
            pick.plan.compensation.m = compose::Identity3();
          } else {
            pick.track.color = pick.plan.output.tag;
          }
        }
        auto enc = OpenEncoderForOutput(p.name, q, pick.track, opts.bitrate, &pick.choice);
        if (!enc.ok()) {
          const std::string& why = enc.status.errorMessage;
          refusals += (refusals.empty() ? "" : "; ") +
                      (why.find(p.name) != std::string::npos ? why : p.name + ": " + why);
          opened.status = codec::Status::Fail(enc.status.errorCode.c_str(), enc.status.errorMessage);
          return opened;
        }
        picks[p.name] = pick;
        opened.value = std::move(enc.value);
        return opened;
      });
  opts.encoderDecision = selected.decision;
  if (!selected.ok()) {
    if (keptHdr) {
      // No encoder here writes 10-bit HEVC from the compositor (getHdrExportSupport says so).
      Status fail = Status::Fail(
          kErrHdrExportUnsupported,
          "keep-HDR export: no 10-bit HEVC encoder input on this device (" +
              (refusals.empty() ? selected.status.errorMessage
                                : refusals + "; then: " + selected.status.errorMessage) +
              ")");
      fail.codecReason = codec::ReasonName(selected.decision.fallbackReason);
      fail.codecTier = codec::TierName(selected.decision.tier);
      return fail;
    }
    Status fail = Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
    fail.codecReason = codec::ReasonName(selected.decision.fallbackReason);
    fail.codecTier = codec::TierName(selected.decision.tier);
    return fail;
  }
  std::unique_ptr<EncoderBackend> encoder = std::move(selected.backend);
  struct EncoderCloser {
    EncoderBackend* enc;
    ~EncoderCloser() {
      if (enc) enc->Close();
    }
  } encoderCloser{encoder.get()};
  const EncoderPick pick = picks[selected.decision.provider];
  encTrack.color = pick.track.color;
  opts.report.encoderInput = EncoderInputName(pick.choice.mode);
  opts.report.encoderInputWhy = pick.choice.why;
  opts.report.colourPlan = pick.plan.why;
  opts.report.color = encTrack.color;
  opts.report.bitDepth = outBits;
  opts.report.hdr = encTrack.hdr;

  auto sinkR = platform->MakeSink(encoder.get(), pick.choice.mode, pick.plan.output,
                                  pick.plan.compensation, outW, outH);
  if (!sinkR.ok()) {
    return sinkR.status;
  }
  std::unique_ptr<OutputSink> sink = std::move(sinkR.value);
  EncodePipeline pipe(&renderer, sink.get());
  {
    auto st = pipe.Begin(outW, outH, compose::SelectCanvasFormat(device->caps(), outBits));
    if (!st.ok) return st;
  }
  VIDEO_LOGI("video.export gpu %s %dx%d frames=%lld decode=%s encoder=%s input=%s colour=%s",
             opts.report.renderer.c_str(), outW, outH,
             static_cast<long long>(comp.frameCount()), opts.report.decodePath.c_str(),
             selected.decision.provider.c_str(), opts.report.encoderInput.c_str(),
             pick.plan.why.c_str());

  const int64_t frames = comp.frameCount();
  int64_t next = 0;
  int64_t mux_encodedUs = 0;
  const double t0 = NowMs();
  ExportGate& gate = ExportGate::Instance();
  auto push = [&](std::vector<EncodedPacket>* out, bool* done) -> Status {
    if (Cancelled(job.cancel)) {
      return Status::Fail(kErrCancelled, "export");
    }
    if (!gate.open()) {
      // iOS: the app left the foreground. The frames already submitted finish
      // (the GPU may still run them), then the export waits for the GPU.
      Status st = pipe.Poll(out);
      if (!st.ok) return st;
      ++opts.report.pauses;
      VIDEO_LOGI("video.export paused at frame %lld", static_cast<long long>(next));
      if (job.progress) job.progress(next > 0 ? mux_encodedUs : 0, ExportPhase::Paused);
      if (!gate.WaitOpen(job.cancel)) {
        return Status::Fail(kErrCancelled, "export");
      }
      VIDEO_LOGI("video.export resumed at frame %lld", static_cast<long long>(next));
      if (job.progress) job.progress(next > 0 ? mux_encodedUs : 0, ExportPhase::Resumed);
    }
    if (next >= frames) {
      *done = true;
      return Status::Ok();
    }
    OutputFrame f;
    auto st = comp.FrameAt(next, &f);
    if (!st.ok) return st;
    auto scene = comp.SceneFor(f);
    if (!scene.ok()) return scene.status;
    SourceFrameSet::Bound bound;
    st = source.Bind(static_cast<size_t>(next), &pipe, out, &bound);
    if (!st.ok) return st;
    st = pipe.Push(scene.value, bound.Lookup(), std::move(bound.leases), f.outPtsUs, out);
    if (!st.ok) return st;
    ++next;
    return Status::Ok();
  };

  // H.264 / HEVC need their parameter sets before the muxer header; the
  // shared bounded wait (flush-for-config for 1-3-frame clips).
  std::vector<EncodedPacket> pending;
  bool framesDone = false;
  bool flushed = false;
  int primed = 0;
  if (opts.codec != VideoCodec::Vp9) {
    auto st = PrimeEncoderConfig([&] { return !encoder->CodecConfig().empty(); }, push,
                                 [&](std::vector<EncodedPacket>* out) { return pipe.Finish(out); },
                                 &pending, &framesDone, &flushed, &primed);
    if (!st.ok) return st;
  }

  DolbyVisionConfig dvOut;
  if (dvRegenerate) {
    if (!HevcPacketsHaveDolbyVisionRpu(pending)) {
      return Status::Fail(kErrHdrExportUnsupported,
                          "dolbyVision 'regenerate': " + selected.decision.provider +
                              " wrote no Dolby Vision RPU here (needs VideoToolbox on iOS 18 / "
                              "macOS 15); export with dolbyVision 'drop'");
    }
    dvOut.profile = 8;
    dvOut.level = DolbyVisionLevel(outW, outH, comp.fps());
    dvOut.compatibility = 4;
    dvOut.rpu = true;
    dvOut.baseLayer = true;
    opts.report.dolbyVision = "8.4";
  }
  ExportMuxer mux;
  {
    ExportMuxSpec ms;
    ms.outPath = job.outPath;
    ms.format = job.format;
    ms.codec = opts.codec;
    ms.width = outW;
    ms.height = outH;
    ms.bitrate = opts.bitrate;
    ms.frameDurUs = std::max(1, 1000000 / comp.fps());
    ms.totalUs = comp.durationUs();
    ms.color = encTrack.color;
    ms.bitDepth = outBits;
    ms.hdr = encTrack.hdr;
    ms.dolbyVision = dvOut;
    ms.codecConfig = encoder->CodecConfig();
    ms.pcm = job.pcm;
    ms.pcmRequired = opts.audioSource == ExportAudioSource::Pcm;
    ms.texts = &opts.textTracks;
    auto st = mux.Open(ms);
    if (!st.ok) return st;
  }
  auto write = [&](std::vector<EncodedPacket>* pkts) -> Status {
    for (auto& p : *pkts) {
      auto st = mux.WriteVideo(std::move(p), job.cancel);
      if (!st.ok) return st;
    }
    pkts->clear();
    mux_encodedUs = mux.encodedUs();
    if (job.progress) job.progress(mux.encodedUs(), ExportPhase::Video);
    return Status::Ok();
  };
  {
    auto st = write(&pending);
    if (!st.ok) return st;
  }
  while (!framesDone) {
    std::vector<EncodedPacket> pkts;
    auto st = push(&pkts, &framesDone);
    if (!st.ok) return st;
    st = write(&pkts);
    if (!st.ok) return st;
  }
  if (!flushed) {
    if (Cancelled(job.cancel)) return Status::Fail(kErrCancelled, "export");
    std::vector<EncodedPacket> tail;
    auto st = pipe.Finish(&tail);
    if (!st.ok) return st;
    st = write(&tail);
    if (!st.ok) return st;
  }
  const double ms = NowMs() - t0;
  const auto& ps = pipe.stats();
  opts.report.frames = frames;
  opts.report.renderMs = ps.renderMs;
  opts.report.sceneMs = ps.sceneMs;
  opts.report.recordMs = ps.recordMs;
  opts.report.submitMs = ps.submitMs;
  opts.report.presentMs = sink->presentMs();
  opts.report.encoderWaitMs = ps.waitMs;
  opts.report.setupMs = t0 - setup0;
  opts.report.width = outW;
  opts.report.height = outH;
  opts.report.durationUs = comp.durationUs();
  opts.report.videoMs = ms;
  opts.report.configAfterFrames = primed;
  opts.report.configByFlush = flushed;
  VIDEO_LOGI("video.export gpu done frames=%lld %.1f ms (%.1f fps) render %.1f ms wait %.1f ms "
             "slotWaits=%d maxInFlight=%d config=%d%s %s",
             static_cast<long long>(frames), ms, ms > 0 ? frames * 1000.0 / ms : 0.0, ps.renderMs,
             ps.waitMs, ps.slotWaits, ps.maxInFlight, primed, flushed ? " (flush)" : "",
             source.Stats().c_str());

  // The decoder and the encoder go before the rest of the mux. A composition
  // that starts with a long blank opens its first decoder only later: the path
  // is read here, when every decoder that ran has been opened.
  sink.reset();
  encoder->Close();
  encoderCloser.enc = nullptr;
  if (opts.report.decodePath.empty()) opts.report.decodePath = source.path();
  source.Close();
  opts.report.decodedFrames = source.decoded();
  opts.report.decodeWaits = source.starved();
  opts.report.bindMs = source.bindMs();
  opts.report.decoderSeeks = source.seeks();
  opts.report.decoders = source.peakDecoders();
  opts.decoderDecision = source.opened() ? source.decision() : opts.decoderDecision;

  if (job.progress) job.progress(comp.durationUs(), ExportPhase::Finishing);
  auto st = mux.Finish(job.cancel);
  if (!st.ok) return st;
  VIDEO_LOGI("video.export ok format=%s muxer=%s codec=%s %dx%d dur=%lld path=%s",
             job.format.c_str(), mux.muxerName(), VideoCodecName(opts.codec), outW, outH,
             static_cast<long long>(comp.durationUs()), job.outPath.c_str());
  return Status::Ok();
}


}  // namespace

Status RunGpuExportVideo(const GpuExportJob& job) {
  ExportGate& gate = ExportGate::Instance();
  for (int attempt = 0;; ++attempt) {
    const uint64_t closures = gate.closures();
    Status st = RunGpuExportOnce(job);
    if (st.ok || st.errorCode == kErrCancelled) return st;
    if (IsDecoderSessionLost(st)) {
      // VideoToolbox invalidated a decoder's session (the background): a pause
      // broke the attempt even when the gate did not see it close.
      st = Status::Fail(kErrExportRestart, "the decoder session was invalidated: " + st.errorMessage);
    }
    // A pause broke the attempt: the GPU refused frames, VideoToolbox came
    // back with other parameter sets, or it invalidated a decoder's session. The file of the attempt is gone (the
    // muxer removes an unfinished file); start over once, from a clear state.
    const bool broken = st.errorCode == kErrGpuPaused || st.errorCode == kErrExportRestart ||
                        gate.closures() != closures;
    if (!broken || attempt > 0) {
      if (st.errorCode == kErrGpuPaused || st.errorCode == kErrExportRestart) {
        return Status::Fail(kErrEncodeFailed, "export broken by the background: " + st.errorMessage);
      }
      return st;
    }
    VIDEO_LOGW("video.export starts over after a pause (%s: %s)", st.errorCode.c_str(),
               st.errorMessage.c_str());
    if (!gate.WaitOpen(job.cancel)) return Status::Fail(kErrCancelled, "export");
    if (job.progress) job.progress(0, ExportPhase::Resumed);
    const int pauses = job.opts->report.pauses;
    job.opts->report = ExportReport();
    job.opts->report.pauses = pauses;
  }
}

Status ComputeExportOutputSize(const std::string& bufferId, int maxSide,
                               const compose::FramingWire& framing, int* w, int* h) {
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, bufferId);
  }
  if (entry->packets() == nullptr) {
    return Status::Fail(kErrInvalidState, "the buffer has no video track yet");
  }
  const VideoTrackInfo& t = entry->packets()->track();
  compose::FramingSpec spec;
  // Only the canvas matters here; the looks do not change the size.
  const size_t n = framing.numbers.size();
  const size_t pieces = n >= 4 ? (n - 4) / 5 : 0;
  auto st = compose::ParseFraming(framing, pieces, &spec);
  if (!st.ok) return st;
  st = compose::ValidateCanvas(spec.canvas);
  if (!st.ok) return st;
  compose::CanvasOutputSize(spec.canvas, t.displayWidth, t.displayHeight, t.codedWidth,
                            t.codedHeight, t.transform.rotationDegrees, maxSide, w, h);
  return Status::Ok();
}

namespace {

/**
 * The plan of a still or a thumbnail batch (`exportVideoFrame`,
 * `renderVideoThumbnails`): the composition of `opts` (segments with their
 * sources, or one range) on whole frames. `*clipTime`: no composition was
 * given, the times are clip times.
 */
Status StillPlan(const std::shared_ptr<VideoEntry>& entry, const std::string& bufferId,
                 const VideoExportOptions& opts, LoadedComposition* loaded, ExportPlan* plan,
                 int* fps, bool* clipTime) {
  if (entry->state() == VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "recording live has no export frame");
  }
  if (!entry->timeline() || entry->timeline()->empty()) {
    return Status::Fail(kErrInvalidArgument, "empty timeline");
  }
  const Timeline* tl = entry->timeline();
  auto st = LoadComposition(opts.compositionJson, entry, bufferId, loaded);
  if (!st.ok) return st;
  std::vector<ExportRange> ranges = opts.segments;
  // Without a composition, the times are times of the clip (as before G5).
  *clipTime = ranges.empty() && opts.fromUs <= 0 && opts.toUs < 0;
  if (ranges.empty()) {
    ExportRange r;
    r.fromUs = std::max(opts.fromUs, tl->startUs());
    r.toUs = opts.toUs < 0 ? tl->endUs() : opts.toUs;
    if (r.toUs <= r.fromUs) {
      return Status::Fail(kErrInvalidArgument, "empty export range");
    }
    ranges.push_back(r);
  }
  *fps = compose::ExportFps(tl, entry->packets()->track().nominalFps);
  return BuildLoadedPlan(*loaded, std::move(ranges), *fps, plan);
}

/** RGBA readback of a canvas into an RGB frame of a new or given image buffer. */
image::RgbFrame RgbOf(const std::vector<uint8_t>& rgba, int w, int h) {
  image::RgbFrame rgb;
  rgb.width = w;
  rgb.height = h;
  rgb.rgb.resize(static_cast<size_t>(w) * h * 3);
  for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
    rgb.rgb[i * 3] = rgba[i * 4];
    rgb.rgb[i * 3 + 1] = rgba[i * 4 + 1];
    rgb.rgb[i * 3 + 2] = rgba[i * 4 + 2];
  }
  return rgb;
}

}  // namespace

Status RenderGpuExportStill(const std::string& bufferId, int64_t ptsUs, VideoExportOptions& opts,
                            std::string* imageBufferId) {
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, bufferId);
  }
  LoadedComposition loaded;
  ExportPlan plan;
  int fps = 30;
  bool clipTime = false;
  {
    auto st = StillPlan(entry, bufferId, opts, &loaded, &plan, &fps, &clipTime);
    if (!st.ok) return st;
  }
  const Timeline* tl = entry->timeline();
  if (clipTime) {
    if (ptsUs < tl->startUs() || ptsUs >= tl->endUs()) {
      return Status::Fail(kErrFrameOutOfRange, "ptsUs outside the clip");
    }
    ptsUs = std::max<int64_t>(0, ptsUs - plan.pieces.front().srcFromUs);
  }
  if (ptsUs < 0 || ptsUs >= plan.durationUs) {
    return Status::Fail(kErrFrameOutOfRange, "ptsUs outside the composition");
  }
  const VideoTrackInfo& srcTrack = entry->packets()->track();

  auto created = compose::CreateGpuExportPlatform();
  if (!created.ok()) {
    return created.status;
  }
  std::unique_ptr<GpuExportPlatform> platform = std::move(created.value);
  GpuDevice* device = platform->device();
  Renderer renderer(device);
  compose::text::TextStage texts;
  CompositionInput in;
  int outW = 0;
  int outH = 0;
  {
    auto st = MainInput(entry, plan, fps, opts.maxSide, opts.framing, &in, &outW, &outH);
    if (!st.ok) return st;
  }
  SourceTextures sourceTextures;
  sourceTextures.device = device;
  {
    auto st = AddLoadedSources(loaded, outW, outH, &sourceTextures, &in);
    if (!st.ok) return st;
  }
  OutputFrame frame;
  SourceFrameSet source(platform.get(), loaded, "export:" + bufferId, opts.decodePolicy, 0);
  {
    auto c = Composition::Prepare(in);
    if (!c.ok()) return c.status;
    auto st = c.value.FrameNear(ptsUs, &frame);
    if (!st.ok) return st;
    st = source.Prepare(c.value, {frame});
    if (!st.ok) return st;
    st = source.OpenAhead(0);
    opts.decoderDecision = source.decision();
    if (!st.ok) return st;
  }
  SetOutputColour(srcTrack, source.opened() ? source.firstRange() : srcTrack.range, &in);
  // E25: a still is SDR, with the looks of the export (overrides, LUTs).
  compose::LutTextures luts(device);
  {
    auto st = ApplyLoadedColour(loaded, &luts, &in);
    if (!st.ok) return st;
  }
  OverlayTextures overlayTextures;
  overlayTextures.device = device;
  {
    auto st = UploadOverlays(opts.overlays, outW, outH, &overlayTextures, &in);
    if (!st.ok) return st;
  }
  {
    auto st = texts.Prepare(opts.textsJson, platform.get(), &in);
    if (!st.ok) return st;
  }
  auto prepared = Composition::Prepare(in);
  if (!prepared.ok()) return prepared.status;
  texts.Attach(prepared.value, device, &renderer);
  auto scene = prepared.value.SceneFor(frame);
  if (!scene.ok()) return scene.status;
  SourceFrameSet::Bound bound;
  {
    auto st = source.Bind(0, nullptr, nullptr, &bound);
    if (!st.ok) return st;
  }
  std::vector<uint8_t> rgba(static_cast<size_t>(outW) * outH * 4);
  {
    compose::StillReadback still(&renderer);
    auto ticket = still.Request(scene.value, bound.Lookup(), std::move(bound.leases));
    if (!ticket.ok()) return ticket.status;
    Status st = still.ReadWait(ticket.value, rgba.data(), static_cast<size_t>(outW) * 4, 5000.0, 500);
    if (!st.ok) return st;
  }
  bound.frames.clear();
  source.Close();
  image::RgbFrame rgb = RgbOf(rgba, outW, outH);
  rgb.sourceVideoBufferId = bufferId;
  rgb.sourcePtsUs = frame.outPtsUs;
  rgb.sourceFrameIndex = frame.blank || frame.source != 0 ? -1 : frame.sourceFrame;
  const std::string img = image::ImageRegistry::Instance().CreateEmpty();
  if (!image::ImageRegistry::Instance().AppendRgbFrame(img, std::move(rgb),
                                                       image::ImageThresholdPathType::HeapOrigin)) {
    image::ImageRegistry::Instance().Release(img);
    return Status::Fail(kErrInvalidArgument, "append rgb");
  }
  *imageBufferId = img;
  VIDEO_LOGI("video.still gpu %s %dx%d t=%lld frame=%lld source=%d%s decoders=%d",
             platform->description().c_str(), outW, outH, static_cast<long long>(ptsUs),
             static_cast<long long>(frame.sourceFrame), frame.source, frame.blank ? " (blank)" : "",
             source.opened_count());
  return Status::Ok();
}

Status RenderGpuThumbnails(const std::string& bufferId, const std::vector<int64_t>& timesUs,
                           VideoExportOptions& opts, GpuThumbnails* out) {
  const double t0 = NowMs();
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, bufferId);
  }
  if (entry->state() == VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "recording live has no thumbnails");
  }
  if (timesUs.empty()) {
    return Status::Fail(kErrInvalidArgument, "no thumbnail times");
  }
  LoadedComposition loaded;
  ExportPlan plan;
  int fps = 30;
  bool clipTime = false;
  {
    auto st = StillPlan(entry, bufferId, opts, &loaded, &plan, &fps, &clipTime);
    if (!st.ok) return st;
  }
  const Timeline* tl = entry->timeline();
  const VideoTrackInfo& srcTrack = entry->packets()->track();
  std::vector<int64_t> times = timesUs;
  for (int64_t& t : times) {
    if (clipTime) {
      if (t < tl->startUs() || t >= tl->endUs()) {
        return Status::Fail(kErrFrameOutOfRange, "a thumbnail time is outside the clip");
      }
      t = std::max<int64_t>(0, t - plan.pieces.front().srcFromUs);
    }
    if (t < 0 || t >= plan.durationUs) {
      return Status::Fail(kErrFrameOutOfRange, "a thumbnail time is outside the composition");
    }
  }

  auto created = compose::CreateGpuExportPlatform();
  if (!created.ok()) {
    return created.status;
  }
  std::unique_ptr<GpuExportPlatform> platform = std::move(created.value);
  Renderer renderer(platform->device());
  CompositionInput in;
  int outW = 0;
  int outH = 0;
  {
    auto st = MainInput(entry, plan, fps, opts.maxSide, opts.framing, &in, &outW, &outH);
    if (!st.ok) return st;
  }
  SourceTextures sourceTextures;
  sourceTextures.device = platform->device();
  {
    auto st = AddLoadedSources(loaded, outW, outH, &sourceTextures, &in);
    if (!st.ok) return st;
  }
  // The output frames to show; each source's frames are decoded for them in that order.
  std::vector<OutputFrame> frames;
  SourceFrameSet source(platform.get(), loaded, "export:" + bufferId, opts.decodePolicy, 0);
  {
    auto c = Composition::Prepare(in);
    if (!c.ok()) return c.status;
    for (int64_t t : times) {
      OutputFrame f;
      auto st = c.value.FrameNear(t, &f);
      if (!st.ok) return st;
      frames.push_back(f);
    }
    auto st = source.Prepare(c.value, frames);
    if (!st.ok) return st;
    st = source.OpenAhead(0);
    opts.decoderDecision = source.decision();
    if (!st.ok) return st;
  }
  SetOutputColour(srcTrack, source.opened() ? source.firstRange() : srcTrack.range, &in);
  compose::LutTextures luts(platform->device());
  {
    auto st = ApplyLoadedColour(loaded, &luts, &in);
    if (!st.ok) return st;
  }
  auto prepared = Composition::Prepare(in);
  if (!prepared.ok()) return prepared.status;
  const Composition comp = std::move(prepared.value);

  const std::string img = image::ImageRegistry::Instance().CreateEmpty();
  auto fail = [&](Status st) {
    image::ImageRegistry::Instance().Release(img);
    return st;
  };
  std::vector<uint8_t> rgba(static_cast<size_t>(outW) * outH * 4);
  compose::StillReadback still(&renderer);
  for (size_t i = 0; i < frames.size(); ++i) {
    const OutputFrame& frame = frames[i];
    auto scene = comp.SceneFor(frame);
    if (!scene.ok()) return fail(scene.status);
    SourceFrameSet::Bound bound;
    {
      auto st = source.Bind(i, nullptr, nullptr, &bound);
      if (!st.ok) return fail(st);
    }
    auto ticket = still.Request(scene.value, bound.Lookup(), std::move(bound.leases));
    if (!ticket.ok()) return fail(ticket.status);
    // Read before the next frame binds: a SurfaceTexture holds one image, and
    // its lease goes back only once this still's GPU work completed.
    {
      Status st = still.ReadWait(ticket.value, rgba.data(), static_cast<size_t>(outW) * 4, 5000.0, 300);
      if (!st.ok) return fail(st);
    }
    const bool own = !frame.blank && frame.source == 0;
    image::RgbFrame rgb = RgbOf(rgba, outW, outH);
    rgb.sourceVideoBufferId = bufferId;
    rgb.sourcePtsUs = own ? frame.sourcePtsUs : -1;
    rgb.sourceFrameIndex = own ? frame.sourceFrame : -1;
    if (!image::ImageRegistry::Instance().AppendRgbFrame(
            img, std::move(rgb), image::ImageThresholdPathType::HeapOrigin)) {
      return fail(Status::Fail(kErrInvalidArgument, "append rgb"));
    }
    out->outPtsUs.push_back(frame.outPtsUs);
    out->sourceFrames.push_back(own ? frame.sourceFrame : -1);
    out->sourcePtsUs.push_back(own ? frame.sourcePtsUs : -1);
  }
  out->decodePath = source.path();
  const int64_t decoded = source.decoded();
  const int seeks = source.seeks();
  source.Close();
  out->imageBufferId = img;
  out->width = outW;
  out->height = outH;
  out->renderer = platform->description();
  out->renderMs = NowMs() - t0;
  VIDEO_LOGI("video.thumbnails gpu %s %dx%d n=%zu decoded=%lld seeks=%d %.1f ms",
             out->renderer.c_str(), outW, outH, frames.size(), static_cast<long long>(decoded),
             seeks, out->renderMs);
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx

#else  // HAVE_FFMPEG

namespace sherpa_onnx {
namespace video {
Status RunGpuExportVideo(const GpuExportJob&) {
  return Status::Fail(kErrFfmpegDisabled, "exportVideo mux");
}
Status RenderGpuExportStill(const std::string&, int64_t, VideoExportOptions&, std::string*) {
  return Status::Fail(kErrFfmpegDisabled, "exportVideoFrame");
}
Status RenderGpuThumbnails(const std::string&, const std::vector<int64_t>&, VideoExportOptions&,
                           GpuThumbnails*) {
  return Status::Fail(kErrFfmpegDisabled, "renderVideoThumbnails");
}
// The bridges call it in every build (a build without FFmpeg cannot export).
Status ComputeExportOutputSize(const std::string&, int, const std::vector<double>&, int*, int*) {
  return Status::Fail(kErrFfmpegDisabled, "getExportOutputSize");
}
}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
