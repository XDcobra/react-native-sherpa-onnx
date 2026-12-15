#include "preview/CompositorRenderer.h"

#include "compose/CanvasFormat.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecSelector.h"
#include "compose/ColorStage.h"
#include "compose/CompositionDescription.h"
#include "compose/DecodeAhead.h"
#include "compose/FrameLifetime.h"
#include "compose/GpuDecodeSession.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportPlan.h"
#include "preview/FrameScheduler.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

constexpr size_t kReadyDepth = 3;
// Enough for a B-frame reorder: a decoder in decode order (VideoToolbox).
constexpr size_t kReorderDepth = 6;
constexpr size_t kMaxFrameJobs = 2;
constexpr size_t kMeanWindow = 60;
constexpr int64_t kEosOutputQuietNs = 1'000'000'000LL;
constexpr int kBindTries = 2500;  // x 200 us
// Lost decoder sessions opened again with no frame shown in between (X-4).
constexpr int kMaxLostInARow = 3;

int64_t SteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double MsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void PushMean(std::deque<double>* q, double v) {
  q->push_back(v);
  while (q->size() > kMeanWindow) q->pop_front();
}

double Mean(const std::deque<double>& q) {
  if (q.empty()) return 0;
  double s = 0;
  for (double v : q) s += v;
  return s / static_cast<double>(q.size());
}

bool IsDecoderProblem(const Status& st) {
  return st.errorCode == kErrCodecUnsupported || st.errorCode == kErrDecodeFailed ||
         st.errorCode == kErrDecoderUnavailable || st.errorCode == kErrSwDecoderDisabled;
}

}  // namespace

/** The clip as one composition piece, rebuilt when a live clip grew past it. */
struct CompositorRenderer::CompositionHolder {
  compose::Composition comp;
  int64_t firstSource = 0;
  int64_t frames = 0;
  /** E5: the overlays of a composition, uploaded; released through the device with the holder. */
  std::unique_ptr<compose::OverlayTextures> overlays;
  /** E24: the images of the composition's sources. */
  std::unique_ptr<SourceTextures> sources;
  /** E25: the composition's LUTs. */
  std::unique_ptr<compose::LutTextures> luts;
};

CompositorRenderer::CompositorRenderer(CompositorOptions options)
    : opts_(std::move(options)), watchdog_(opts_.silenceTimeoutNs) {
  if (!opts_.now) opts_.now = SteadyNs;
  if (!opts_.makePlatform) opts_.makePlatform = compose::CreateGpuExportPlatform;
}

CompositorRenderer::~CompositorRenderer() { Close(); }

int64_t CompositorRenderer::Now() const { return opts_.now(); }

Status CompositorRenderer::Configure(const VideoTrackInfo& track) {
  Close();
  {
    std::lock_guard<std::mutex> lock(mu_);
    track_ = track;
    StopSequenceLocked();
    seqComp_.reset();
    decoder_.reset();
    ready_.clear();
    displayByPts_.clear();
    firstQueued_ = firstSeen_ = false;
    eosWanted_ = eosSignaled_ = eosFired_ = false;
    failed_ = failReported_ = false;
    failure_ = Status::Ok();
    lostInARow_ = 0;
    lostPending_ = false;
    watchdog_ = SilenceWatchdog(opts_.silenceTimeoutNs);
  }
  if (!opts_.makePresenter) {
    return Status::Fail(kErrPreviewRenderFailed, "compositor preview without a view");
  }
  {
    std::lock_guard<std::mutex> lock(jobsMu_);
    stop_ = false;
    running_ = true;
    opened_ = openDone_ = reopening_ = false;
    openStatus_ = Status::Ok();
    renderFailure_ = Status::Ok();
    published_.reset();
    jobs_.clear();
    events_.clear();
    readouts_ = CompositorReadouts();
  }
  thread_ = std::thread([this] { RenderThread(); });
  return Status::Ok();
}

bool CompositorRenderer::WaitOpen(int64_t timeoutUs) {
  std::unique_lock<std::mutex> lock(jobsMu_);
  jobsCv_.wait_for(lock, std::chrono::microseconds(timeoutUs), [&] { return openDone_ || stop_; });
  return opened_;
}

// --- Pump thread ---------------------------------------------------------------

Status CompositorRenderer::Submit(const EncodedPacket& pkt, bool displayFlag, uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  renderGen_.store(gen);
  if (!decoder_ || failed_) {
    return Status::Fail(kErrTryAgain, "compositor decoder not open");
  }
  displayByPts_[pkt.ptsUs] = displayFlag;
  Status st = decoder_->Submit(pkt);
  if (!st.ok && IsDecoderSessionLost(st)) {
    // Opened again on the render thread; the player seeks once it is back.
    LoseDecoderLocked(st);
    return Status::Fail(kErrTryAgain, "the decoder is being opened again");
  }
  if (!st.ok) {
    displayByPts_.erase(pkt.ptsUs);
    if (st.errorCode == kErrTryAgain) {
      watchdog_.OnInputRefused();
    }
    return st;
  }
  watchdog_.OnInput(Now());
  // What the decoder made comes out at once: a CPU decoder (FFmpeg) keeps
  // every decoded frame until it is taken, so `ReadyForMore` only bounds the
  // feed if the frames are counted here (as the platform FFmpeg renderer does).
  (void)PullLocked(SIZE_MAX);
  return Status::Ok();
}

bool CompositorRenderer::PullLocked(size_t limit) {
  bool got = false;
  while (decoder_ && ready_.size() < limit) {
    DecodedRawFrame f;
    if (!decoder_->Receive(&f)) break;
    got = true;
    watchdog_.OnOutput();
    lastOutputNs_ = Now();
    Ready r;
    auto it = displayByPts_.find(f.ptsUs);
    if (it != displayByPts_.end()) {
      r.display = it->second;
      displayByPts_.erase(it);
    } else if (prerollUntilUs_ > 0 && f.ptsUs < prerollUntilUs_) {
      r.display = false;
    }
    r.pres = f.presentationIndex >= 0
                 ? f.presentationIndex
                 : (opts_.timeline != nullptr ? opts_.timeline->SampleAtPts(f.ptsUs) : -1);
    r.schedPtsUs = f.ptsUs;
    r.frame = std::move(f);
    if (inOrder_) {
      ready_.push_back(std::move(r));
    } else {
      // Decode order in, presentation order out.
      auto at = std::upper_bound(ready_.begin(), ready_.end(), r.frame.ptsUs,
                                 [](int64_t pts, const Ready& x) { return pts < x.frame.ptsUs; });
      ready_.insert(at, std::move(r));
    }
  }
  return got;
}

bool CompositorRenderer::ReadyForMore() const {
  std::lock_guard<std::mutex> lock(mu_);
  return decoder_ != nullptr && !failed_ && !eosWanted_ && ready_.size() < readyDepth_;
}

void CompositorRenderer::SetPrerollUntil(int64_t tUs) {
  std::lock_guard<std::mutex> lock(mu_);
  prerollUntilUs_ = tUs;
}

void CompositorRenderer::Flush(uint64_t gen) {
  std::unique_lock<std::mutex> lock(mu_);
  gen_ = gen;
  renderGen_.store(gen);
  firstQueued_ = false;
  firstSeen_ = false;
  expectedNext_ = -1;
  displayByPts_.clear();
  prerollUntilUs_ = 0;
  const bool sequence = opts_.composition != nullptr;
  // E5: the frame supply stops first (its thread stops decoding before the
  // buffers of what it handed out are taken back).
  StopSequenceLocked();
  ready_.clear();  // their decoder buffers go back unshown
  watchdog_.OnFlush();
  // A compositor that failed for good (no GPU, no view) says so again after
  // the player's retry seek, so the player reaches its error state.
  if (failed_) failReported_ = false;
  // A sequence ends without a decoder end-of-stream from here: its session
  // restarts the decoder with a flush at its next start.
  const bool afterEos = eosSignaled_ && !sequence;
  bool flushAfterEos = false;
  eosWanted_ = eosSignaled_ = eosFired_ = false;
  {
    // Frames handed to the render thread and not started go back too; a frame
    // being bound is finished first: a decoder flush takes back the buffers
    // it handed out (G5's stale SurfaceTexture frames).
    std::unique_lock<std::mutex> jl(jobsMu_);
    for (auto it = jobs_.begin(); it != jobs_.end();) {
      it = it->kind == JobKind::Frame ? jobs_.erase(it) : std::next(it);
    }
    jobsCv_.wait_for(jl, std::chrono::seconds(2), [&] { return !busy_; });
    events_.clear();
    // An Android MediaCodec decoder (frames through a SurfaceTexture) returns
    // to the flushed state after the end of the stream, as MediaCodec
    // documents; a new instance cost a decoder start and a visible pause at
    // every loop. Other decoders get a new instance after the end of the stream.
    flushAfterEos =
        readouts_.decodePath == "surface-texture" || readouts_.decodePath == "yuv-target";
  }
  if (!decoder_) return;
  if (afterEos && !flushAfterEos) {
    // After end of stream a flush is not enough on some decoders: the next
    // loop / seek decodes from a new instance of the same decoder.
    decoder_.reset();
    std::lock_guard<std::mutex> jl(jobsMu_);
    published_.reset();
    reopening_ = true;
    Job j;
    j.kind = JobKind::Reopen;
    jobs_.push_back(std::move(j));
    jobsCv_.notify_all();
    return;
  }
  // A sequence's DecodeAhead session flushes the decoder when it starts.
  if (!sequence) (void)decoder_->Flush();
}

void CompositorRenderer::StopSequenceLocked() {
  if (mainCarry_) {
    mainCarry_ = false;
    mainCarryFrame_ = DecodedRawFrame();
    if (ahead_) ahead_->Bound();
  }
  layers_.Stop();
  if (ahead_) {
    ahead_->Stop();
    ahead_.reset();
  }
  seqActive_ = false;
  seqRequested_ = false;
  seqOut_.clear();
}

Status CompositorRenderer::StartSequence(int64_t tUs, uint64_t gen, bool soft) {
  std::lock_guard<std::mutex> lock(mu_);
  if (opts_.composition == nullptr) {
    return Status::Fail(kErrComposeInternal, "compositor without a composition");
  }
  gen_ = gen;
  renderGen_.store(gen);
  StopSequenceLocked();
  ready_.clear();
  // A soft restart keeps the clock's rules: no frame shown at once, no first-frame event.
  firstQueued_ = soft;
  firstSeen_ = soft;
  eosWanted_ = eosSignaled_ = eosFired_ = false;
  seqRequested_ = true;
  seqRequestUs_ = tUs;
  return Status::Ok();
}

bool CompositorRenderer::TakeSequenceFrameLocked(const compose::OutputFrame& of, Ready* r) {
  // The clip's frame first (it waits in the carry while a layer's is not decoded).
  const bool clip = !of.blank && of.source == 0;
  if (clip && !mainCarry_) {
    if (!ahead_) {
      FailLocked(Status::Fail(kErrComposeInternal, "composition without the clip's decoder"));
      return false;
    }
    int64_t pres = -1;
    DecodedRawFrame f;
    Status st = ahead_->Take(&pres, &f, 0);
    if (!st.ok) {
      // Nothing ready yet, or the decoder failed (then `failedAt` says so).
      if (ahead_->failedAt() >= 0) {
        if (IsDecoderSessionLost(st)) {
          LoseDecoderLocked(st);
        } else {
          FailLocked(st);
        }
      }
      return false;
    }
    if (pres != of.sourceFrame) {
      FailLocked(Status::Fail(kErrDecodeFailed, "composition decode out of order"));
      return false;
    }
    mainCarry_ = true;
    mainCarryPres_ = pres;
    mainCarryFrame_ = std::move(f);
  }
  Status fail = Status::Ok();
  if (!layers_.Pull(*seqComp_, of, &r->parts, &fail)) {
    if (!fail.ok && IsDecoderSessionLost(fail)) {
      LoseDecoderLocked(fail);
    } else if (!fail.ok) {
      FailLocked(fail);
    }
    return false;
  }
  // No decoded frame of the clip: a blank, a still, or a segment of another source.
  r->blank = !clip;
  if (clip) {
    r->pres = mainCarryPres_;
    r->frame = std::move(mainCarryFrame_);
    r->ahead = ahead_;
    mainCarry_ = false;
  }
  if (clip || !r->parts.empty()) {
    watchdog_.OnOutput();
    lastOutputNs_ = Now();
  }
  return true;
}

bool CompositorRenderer::PullSequenceLocked(size_t limit) {
  bool got = false;
  if (!seqActive_ || !seqComp_) return false;
  const int64_t total = seqComp_->frameCount();
  while (!failed_ && ready_.size() < limit && nextOut_ < total) {
    compose::OutputFrame of;
    Status st = seqComp_->FrameAt(nextOut_, &of);
    if (!st.ok) {
      FailLocked(st);
      break;
    }
    Ready r;
    r.outIndex = nextOut_;
    r.schedPtsUs = of.outPtsUs;
    if (!TakeSequenceFrameLocked(of, &r)) break;
    ready_.push_back(std::move(r));
    ++nextOut_;
    got = true;
  }
  if (nextOut_ >= total && !eosSignaled_) {
    // Every output frame was taken: the end is signalled once they were shown.
    eosWanted_ = eosSignaled_ = true;
    lastOutputNs_ = Now();
  }
  return got;
}

void CompositorRenderer::SignalEos(uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  if (eosWanted_) return;
  eosWanted_ = true;
  watchdog_.OnNoMoreInput();
  (void)TrySignalEndLocked();
}

bool CompositorRenderer::TrySignalEndLocked() {
  if (eosSignaled_ || !decoder_) return eosSignaled_;
  // SignalEnd waits for an input slot while the decoder emits; with no frame
  // of ours holding its output buffers it gets one at once.
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    for (const auto& j : jobs_) {
      if (j.kind == JobKind::Frame) return false;
    }
    if (busy_) return false;
  }
  // A reordering decoder may hold back the very frame the sorted queue waits
  // for; only the end of input lets it out.
  if (inOrder_ && !ready_.empty()) return false;
  (void)decoder_->SignalEnd();
  eosSignaled_ = true;
  lastOutputNs_ = Now();
  return true;
}

void CompositorRenderer::ReleaseReady(Ready* r) {
  // A dropped composition frame is as good as bound for its decode-ahead.
  if (r->ahead && !r->blank) r->ahead->Bound();
  r->ahead.reset();
  if (!r->parts.empty()) {
    // E24: a layer frame decoded once for several output frames goes on to the next.
    std::vector<std::vector<LayerPart>*> later;
    for (size_t i = 1; i < ready_.size(); ++i) later.push_back(&ready_[i].parts);
    layers_.Drop(&r->parts, later);
  }
}

bool CompositorRenderer::LayerSourcesChanged(const PreviewCompositionSpec& spec) const {
  std::vector<std::string> want;
  if (spec.loaded) {
    for (size_t k = 1; k < spec.loaded->ids.size(); ++k) {
      if (!spec.loaded->ids[k].empty()) want.push_back(spec.loaded->ids[k]);
    }
  }
  std::vector<std::string> open = layers_.openIds();
  std::sort(want.begin(), want.end());
  std::sort(open.begin(), open.end());
  return want != open;
}

void CompositorRenderer::FailLocked(Status st) {
  if (failed_) return;
  failed_ = true;
  failure_ = std::move(st);
}

void CompositorRenderer::LoseDecoderLocked(const Status& st) {
  if (failed_ || !decoder_) return;
  if (++lostInARow_ > kMaxLostInARow) {
    FailLocked(Status::Fail(kErrPreviewRenderFailed,
                            "the decoder lost its session again after being opened again: " +
                                st.errorMessage));
    return;
  }
  VIDEO_LOGW("video.preview compositor: decoder session lost (%s); opening it again",
             st.errorMessage.c_str());
  // Every frame of the old session goes: those decoded, handed to the render
  // thread and not started, and the decode-aheads' (stopped first).
  StopSequenceLocked();
  ready_.clear();
  displayByPts_.clear();
  expectedNext_ = -1;
  decoder_.reset();
  lostPending_ = true;
  std::lock_guard<std::mutex> jl(jobsMu_);
  for (auto it = jobs_.begin(); it != jobs_.end();) {
    it = it->kind == JobKind::Frame ? jobs_.erase(it) : std::next(it);
  }
  published_.reset();
  reopening_ = true;
  Job j;
  j.kind = JobKind::Reopen;
  j.withLayers = true;
  jobs_.push_back(std::move(j));
  jobsCv_.notify_all();
}

void CompositorRenderer::EnqueueJob(Job job) {
  std::lock_guard<std::mutex> jl(jobsMu_);
  jobs_.push_back(std::move(job));
  jobsCv_.notify_all();
}

void CompositorRenderer::Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) {
  std::vector<Event> events;
  std::function<void(uint64_t, int64_t)> firstCb;
  std::function<void(uint64_t, int64_t)> frameCb;
  std::function<void(uint64_t, int64_t, int64_t)> presentedCb;
  std::function<void(uint64_t)> eosCb;
  std::function<void(Status)> failCb;
  std::function<void(uint64_t)> lostCb;
  uint64_t lostGen = 0;
  Status fail = Status::Ok();
  bool fireEos = false;
  uint64_t eosGen = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    // What the render thread finished: its open, its frames, its failures.
    {
      std::lock_guard<std::mutex> jl(jobsMu_);
      if (openDone_ && !opened_ && !openStatus_.ok) {
        FailLocked(openStatus_);
      }
      if (!renderFailure_.ok) {
        FailLocked(renderFailure_);
        renderFailure_ = Status::Ok();
      }
      if (opened_ && !reopening_ && !decoder_ && published_) {
        // The render thread opened (or reopened) the decoder; from here on
        // the pump thread makes its calls.
        decoder_ = published_;
        inOrder_ = publishedInOrder_;
        readyDepth_ = inOrder_ ? kReadyDepth : kReorderDepth;
      }
      if (opts_.composition != nullptr) {
        // E5: the decoder's frames come through a DecodeAhead in output order.
        inOrder_ = true;
        readyDepth_ = kReadyDepth;
        if (publishedComp_ != seqComp_ && publishedComp_ != nullptr && !recomposing_) {
          seqComp_ = publishedComp_;
        }
      }
      for (auto& e : events_) {
        if (e.gen == gen_) events.push_back(e);
      }
      events_.clear();
    }
    if (opts_.afterFrameEventsCollectedForTest) opts_.afterFrameEventsCollectedForTest();
    if (failed_ && !failReported_) {
      failReported_ = true;
      fail = failure_;
      failCb = onFailed;
    }
    if (decoder_ && !failed_) {
      // Decoded frames, up to the queue depth (deeper for a decode-order decoder).
      const bool sequence = opts_.composition != nullptr;
      if (sequence && seqRequested_ && seqComp_ != nullptr && !seqActive_ && !recomposing_) {
        // E5: start decoding at the requested output time. The frame nearest
        // to it comes first; the rest of the output follows in order, jumps
        // between ranges included (the export's decode-ahead and session).
        seqRequested_ = false;
        compose::OutputFrame first;
        Status st = seqComp_->FrameNear(seqRequestUs_, &first);
        if (!st.ok) {
          FailLocked(st);
        } else {
          std::vector<int64_t> sequence_pres;
          seqOut_.clear();
          const int64_t total = seqComp_->frameCount();
          for (int64_t k = first.index; k < total; ++k) {
            compose::OutputFrame of;
            if (!seqComp_->FrameAt(k, &of).ok) break;
            // The clip's decoder decodes the clip's frames; other sources have their own (E24).
            if (of.blank || of.source != 0) continue;
            sequence_pres.push_back(of.sourceFrame);
            seqOut_.push_back(k);
          }
          layers_.Start(layers_.published(), *seqComp_, first.index);
          nextOut_ = first.index;
          eosWanted_ = eosSignaled_ = eosFired_ = false;
          if (sequence_pres.empty()) {
            ahead_.reset();
          } else {
            ahead_ = std::make_shared<compose::DecodeAhead>(
                opts_.entry->packets(), opts_.entry->timeline(), decoder_,
                std::move(sequence_pres), 0);
            ahead_->Start();
          }
          seqActive_ = true;
        }
      }
      // With a sequence of blanks only there is no DecodeAhead: `ahead_` stays null.
      const bool noSource = sequence && seqActive_ && ahead_ == nullptr && !layers_.running();
      bool gotOutput = false;
      if (sequence) {
        if (noSource) {
          // Blanks only: nothing to decode, the frames are the grid.
          const int64_t total = seqComp_ ? seqComp_->frameCount() : 0;
          while (!failed_ && ready_.size() < readyDepth_ && nextOut_ < total) {
            compose::OutputFrame of;
            if (!seqComp_->FrameAt(nextOut_, &of).ok) break;
            Ready r;
            r.outIndex = nextOut_;
            r.schedPtsUs = of.outPtsUs;
            r.blank = true;
            ready_.push_back(std::move(r));
            ++nextOut_;
            gotOutput = true;
          }
          if (seqComp_ && nextOut_ >= total && !eosSignaled_) {
            eosWanted_ = eosSignaled_ = true;
            lastOutputNs_ = Now();
          }
        } else {
          gotOutput = PullSequenceLocked(readyDepth_);
        }
      } else {
        gotOutput = PullLocked(readyDepth_);
      }
      if (!sequence && !gotOutput && watchdog_.Silent(Now())) {
        VIDEO_LOGW("video.preview compositor: decoder %s emitted no frame",
                   readouts_.decoder.c_str());
        FailLocked(Status::Fail(kErrCodecUnsupported,
                                "decoder " + readouts_.decoder + " produced no frame for this stream"));
        failReported_ = true;
        fail = failure_;
        failCb = onFailed;
      }
      // After a flush only the first frame goes until the player has seen it
      // shown: a seek freezes the clock, and frames within two vsyncs of it
      // would otherwise be shown too, before the player pauses (an exact
      // seek showing the frame after its target). The Drain that delivers
      // the first frame's event decides nothing more either; the player acts
      // on that event first (the platform renderers release one frame per
      // Drain and report it at its end, the same order).
      bool firstNow = false;
      for (const auto& e : events) firstNow = firstNow || e.first;
      if (firstNow) firstSeen_ = true;
      bool holdForFirst = firstQueued_ && (!firstSeen_ || firstNow);
      if (recomposing_) {
        // An update changed the frames: the ones queued here are of the old ones.
        std::lock_guard<std::mutex> jl(jobsMu_);
        holdForFirst = holdForFirst || recomposeChangedTiming_;
      }
      // One decision per frame, the platform renderers' rules.
      const int64_t vs = vsyncNs > 0 ? vsyncNs : 16'666'666;
      while (!failed_ && !ready_.empty() && !holdForFirst) {
        size_t frameJobs = 0;
        {
          std::lock_guard<std::mutex> jl(jobsMu_);
          for (const auto& j : jobs_) frameJobs += j.kind == JobKind::Frame ? 1 : 0;
        }
        if (frameJobs >= kMaxFrameJobs) break;
        Ready& head = ready_.front();
        // A decoder in decode order: the queue is sorted, and `expectedNext_`
        // is the frame after the last one that left it (the first after a
        // flush is the keyframe, which decodes first).
        if (!inOrder_ && expectedNext_ >= 0 && head.pres > expectedNext_ &&
            ready_.size() < readyDepth_ && !eosSignaled_) {
          break;  // an earlier frame is still inside the decoder
        }
        const bool behind = !inOrder_ && expectedNext_ >= 0 && head.pres >= 0 &&
                            head.pres < expectedNext_;
        const int64_t waitingExpected = expectedNext_;
        if (head.pres >= 0) expectedNext_ = std::max(expectedNext_, head.pres + 1);
        if (!head.display) {
          ++prerollSkipped_;
          ++stats_.dropped;
          ReleaseReady(&head);
          ready_.pop_front();
          continue;
        }
        if (behind) {
          // Came out after a later frame was shown: showing it now would step back.
          ++dropped_;
          ++stats_.dropped;
          ReleaseReady(&head);
          ready_.pop_front();
          continue;
        }
        Job job;
        job.kind = JobKind::Frame;
        job.gen = gen_;
        if (!firstQueued_) {
          // Seeking freezes the clock: the first frame does not wait for it.
          job.presentAtNs = 0;
          job.first = true;
          firstQueued_ = true;
        } else {
          const auto d = FrameScheduler::Decide(head.schedPtsUs, clockUs, nowNs, vs, 33333);
          if (d.decision == FrameDecision::Wait) {
            expectedNext_ = waitingExpected;
            break;
          }
          if (d.decision == FrameDecision::Drop) {
            ++dropped_;
            ++stats_.dropped;
            ReleaseReady(&head);
            ready_.pop_front();
            continue;
          }
          job.presentAtNs = opts_.vsync ? opts_.vsync->PresentTimeFor(d.releaseAtNs) : d.releaseAtNs;
        }
        const bool first = job.first;
        job.frame = std::move(head.frame);
        job.outIndex = head.outIndex;
        job.pres = head.pres;
        job.blank = head.blank;
        job.schedPtsUs = head.schedPtsUs;
        job.ahead = std::move(head.ahead);
        job.parts = std::move(head.parts);
        ready_.pop_front();
        EnqueueJob(std::move(job));
        // Nothing after the first frame until the player has seen it shown.
        if (first) break;
      }
      if (eosWanted_ && !eosSignaled_ && !sequence) (void)TrySignalEndLocked();
      // The end: every frame fed came out and was shown (or a decoder that
      // drops frames stayed quiet for a second after the end of input).
      if (eosSignaled_ && !eosFired_ && ready_.empty()) {
        bool idle = false;
        {
          std::lock_guard<std::mutex> jl(jobsMu_);
          // A frame the render thread finished after this Drain collected its
          // events has its shown/presented callbacks pending: the end must not
          // overtake them, it follows in the next Drain.
          idle = !busy_ &&
                 std::none_of(jobs_.begin(), jobs_.end(),
                              [](const Job& j) { return j.kind == JobKind::Frame; }) &&
                 std::none_of(events_.begin(), events_.end(),
                              [this](const Event& e) { return e.gen == gen_; });
        }
        if (idle && (displayByPts_.empty() || Now() - lastOutputNs_ > kEosOutputQuietNs)) {
          eosFired_ = true;
          fireEos = true;
          eosGen = gen_;
          eosCb = onEos;
        }
      }
    }
    if (!events.empty()) lostInARow_ = 0;  // a frame came after the last loss
    if (lostPending_ && !failed_) {
      lostPending_ = false;
      lostCb = onDecoderLost;
      lostGen = gen_;
    }
    for (const auto& e : events) {
      ++stats_.rendered;
      stats_.avOffsetMsMean = stats_.avOffsetMsMean * 0.9 + (e.ptsUs - clockUs) / 10000.0;
      if (e.first) firstCb = onFirstFrameShown;
    }
    if (!events.empty()) {
      frameCb = onFrameShown;
      presentedCb = onFramePresented;
    }
  }
  // Callbacks without the locks: a loop seek flushes this renderer.
  if (failCb) failCb(fail);
  if (lostCb) lostCb(lostGen);
  for (const auto& e : events) {
    if (e.first && firstCb) firstCb(e.gen, e.ptsUs);
    if (frameCb) frameCb(e.gen, e.ptsUs);
    if (presentedCb) presentedCb(e.gen, e.ptsUs, e.presentAtNs);
  }
  if (fireEos && eosCb) eosCb(eosGen);
}

VideoRenderStats CompositorRenderer::stats() const {
  std::lock_guard<std::mutex> lock(mu_);
  return stats_;
}

CompositorReadouts CompositorRenderer::readouts() const {
  CompositorReadouts r;
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    r = readouts_;
    r.gpuMsPerFrame = Mean(gpuMs_);
    r.renderMsPerFrame = Mean(renderMs_);
    r.bindMsPerFrame = Mean(bindMs_);
    r.dynamicRange = opts_.outputRequest.range != compose::DynamicRange::KeepHdr ? "sdr"
                     : opts_.outputRequest.format == compose::HdrFormat::Pq ? "pq"
                                                                             : "hlg";
    r.dynamicRangeReason = opts_.dynamicRangeReason;
    r.dropped += droppedRender_;
  }
  std::lock_guard<std::mutex> lock(mu_);
  r.dropped += dropped_;
  r.prerollSkipped = prerollSkipped_;
  if (failed_) r.openError = failure_.errorCode + ": " + failure_.errorMessage;
  return r;
}

Status CompositorRenderer::CaptureLast(Capture* out, int64_t timeoutUs) {
  Status st = Status::Fail(kErrTryAgain, "capture pending");
  bool done = false;
  Job j;
  j.kind = JobKind::Capture;
  j.capture = out;
  j.captureStatus = &st;
  j.captureDone = &done;
  {
    std::unique_lock<std::mutex> jl(jobsMu_);
    if (!running_ || stop_) {
      return Status::Fail(kErrPreviewInvalidState, "the preview has no view");
    }
    jobs_.push_back(std::move(j));
    jobsCv_.notify_all();
    if (!jobsCv_.wait_for(jl, std::chrono::microseconds(timeoutUs), [&] { return done; })) {
      // The job still points at our locals: take it back if it has not run.
      for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        if (it->kind == JobKind::Capture && it->captureDone == &done) {
          jobs_.erase(it);
          return Status::Fail(kErrTryAgain, "capture timed out");
        }
      }
      jobsCv_.wait(jl, [&] { return done; });
    }
  }
  return st;
}

void CompositorRenderer::Close() {
  {
    // Frames go back before the decoder closes on the render thread.
    std::lock_guard<std::mutex> lock(mu_);
    StopSequenceLocked();
    decoder_.reset();
    ready_.clear();
  }
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    stop_ = true;
    running_ = false;
    jobsCv_.notify_all();
  }
  if (thread_.joinable()) thread_.join();
}

// --- Render thread -------------------------------------------------------------

void CompositorRenderer::RenderThread() {
  Status open = OpenOnRenderThread();
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    opened_ = open.ok;
    openDone_ = true;
    openStatus_ = open;
    if (!open.ok) readouts_.openError = open.errorCode + ": " + open.errorMessage;
    jobsCv_.notify_all();
  }
  if (!open.ok) {
    VIDEO_LOGW("video.preview compositor: open failed %s %s", open.errorCode.c_str(),
               open.errorMessage.c_str());
  }
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> jl(jobsMu_);
      jobsCv_.wait_for(jl, std::chrono::milliseconds(20), [&] { return stop_ || !jobs_.empty(); });
      if (stop_) break;
      if (jobs_.empty()) {
        jl.unlock();
        if (inflight_ && platform_) inflight_->Collect(*platform_->device());
        continue;
      }
      job = std::move(jobs_.front());
      jobs_.pop_front();
      busy_ = true;
      if (job.recompose) job.recompose->started = true;
    }
    if (job.kind == JobKind::Frame) {
      if (opened_ && job.gen == renderGen_.load()) {
        Status st = PresentOnRenderThread(job);
        if (!st.ok && job.gen == renderGen_.load()) {
          VIDEO_LOGW("video.preview compositor: frame failed %s %s", st.errorCode.c_str(),
                     st.errorMessage.c_str());
          std::lock_guard<std::mutex> jl(jobsMu_);
          if (renderFailure_.ok) {
            renderFailure_ = IsDecoderProblem(st)
                                 ? st
                                 : Status::Fail(kErrPreviewRenderFailed, st.errorMessage);
          }
        }
      }
    } else if (job.kind == JobKind::Capture) {
      CaptureOnRenderThread(job);
    } else if (job.kind == JobKind::Reopen) {
      Status st = ReopenDecoderOnRenderThread(job.withLayers);
      std::lock_guard<std::mutex> jl(jobsMu_);
      if (!st.ok && renderFailure_.ok) renderFailure_ = st;
    } else if (job.kind == JobKind::Recompose) {
      // Queued while the render thread opened, it runs after the open (X-1).
      Status st = opened_ ? RecomposeOnRenderThread(job)
                          : Status::Fail(kErrPreviewInvalidState,
                                         "the compositor did not open: " + open.errorMessage);
      std::lock_guard<std::mutex> jl(jobsMu_);
      job.recompose->status = st;
    }
    {
      std::lock_guard<std::mutex> jl(jobsMu_);
      busy_ = false;
      if (job.kind == JobKind::Reopen) reopening_ = false;
      if (job.kind == JobKind::Capture && job.captureDone) *job.captureDone = true;
      if (job.recompose) job.recompose->done = true;
      jobsCv_.notify_all();
    }
  }
  CloseOnRenderThread();
  std::lock_guard<std::mutex> jl(jobsMu_);
  // Captures and updates that never ran.
  for (auto& j : jobs_) {
    if (j.kind == JobKind::Capture && j.captureDone) {
      *j.captureStatus = Status::Fail(kErrPreviewInvalidState, "the preview closed");
      *j.captureDone = true;
    }
    if (j.recompose) {
      j.recompose->status = Status::Fail(kErrPreviewInvalidState, "the preview closed");
      j.recompose->done = true;
    }
  }
  jobs_.clear();
  jobsCv_.notify_all();
}

Status CompositorRenderer::OpenOnRenderThread() {
  auto created = opts_.makePlatform();
  if (!created.ok()) return created.status;
  platform_ = std::move(created.value);
  // Playback: MediaCodec decoders report their buffers through callbacks
  // instead of being polled by the pump.
  platform_->SetCallbackDecoders(true);
  compose::GpuDevice* device = platform_->device();
  renderer_ = std::make_unique<compose::Renderer>(device);
  inflight_ = std::make_unique<compose::InFlightFrames>();
  auto pres = opts_.makePresenter(device);
  if (!pres.ok()) return pres.status;
  presenter_ = std::move(pres.value);
  presentsAtTime_.store(presenter_->PresentsAtTime());

  // `track_` is fixed while the render thread runs (set before it starts).
  const VideoTrackInfo& track = track_;
  const auto found = codec::CodecCatalog::Instance().Find(
      codec::Media::Video, codec::Direction::Decode, VideoCodecName(track.codec));
  if (found.empty()) {
    // No catalog rows (host tests with a bare factory): the registered decoder.
    auto opened = platform_->OpenDecoder("", track);
    if (!opened.ok()) return opened.status;
    source_ = std::move(opened.value);
    decision_ = codec::Decision();
  } else {
    auto req = MakeDisplayRequest(track, opts_.softwareOnly ? codec::Policy::Software : opts_.policy,
                                  opts_.ownerKey);
    // The GPU input takes what a decoder really decodes (HEVC Main10 into a
    // SurfaceTexture or an x420 pixel buffer), not an 8-bit display sink.
    req.stream.gpuInput = true;
    auto selected = codec::Select<compose::GpuSourceDecoder>(
        req, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
          codec::Result<std::unique_ptr<compose::GpuSourceDecoder>> o;
          auto opened = platform_->OpenDecoder(p.name, track);
          if (!opened.ok()) {
            o.status = codec::Status::Fail(opened.status.errorCode.c_str(), opened.status.errorMessage);
            return o;
          }
          o.value = std::make_unique<compose::GpuSourceDecoder>(std::move(opened.value));
          return o;
        });
    if (!selected.ok()) {
      return Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
    }
    source_ = std::move(*selected.backend);
    lease_ = std::move(selected.lease);
    decision_ = selected.decision;
  }
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    readouts_.gpu = platform_->description();
    readouts_.decoder = decision_.provider.empty() ? "factory" : decision_.provider;
    readouts_.decodePath = source_.path;
    readouts_.fellBack = opts_.softwareOnly;
  }
  VIDEO_LOGI("video.preview compositor %s decoder=%s path=%s range=%s",
             platform_->description().c_str(), decision_.provider.c_str(), source_.path.c_str(),
             source_.range == ColorRange::Full ? "full" : "limited");
  Status st = BuildComposition();
  if (!st.ok) return st;
  renderSpec_ = opts_.composition;
  if (opts_.composition != nullptr && opts_.composition->loaded && comp_) {
    // E24: a decoder per further video source, under the decoder budget.
    st = layers_.Open(platform_.get(), *opts_.composition->loaded, comp_->comp, opts_.ownerKey,
                      opts_.softwareOnly ? codec::Policy::Software : opts_.policy);
    if (!st.ok) return st;
  } else {
    // The clip alone: one decoder in the decoder budget (X-7).
    st = layers_.HoldClip(track_, comp_ ? comp_->comp.frameCount() : 1, opts_.ownerKey);
    if (!st.ok) return st;
  }
  std::lock_guard<std::mutex> jl(jobsMu_);
  readouts_.sourceDecoders = layers_.Describe();
  published_ = source_.decoder;
  publishedInOrder_ = source_.presentationOrder;
  return Status::Ok();
}

Status CompositorRenderer::ReopenDecoderOnRenderThread(bool withLayers) {
  if (!platform_) return Status::Fail(kErrPreviewInvalidState, "not open");
  const VideoTrackInfo& track = track_;
  if (inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
  if (source_.decoder) source_.decoder->Close();
  source_ = compose::GpuSourceDecoder();
  auto opened = platform_->OpenDecoder(decision_.provider, track);
  if (!opened.ok()) return opened.status;
  source_ = std::move(opened.value);
  if (withLayers && renderSpec_ && renderSpec_->loaded && comp_ && !layers_.empty()) {
    // X-4: the further sources' decoders lost their sessions with the clip's.
    layers_.Close();
    Status st = layers_.Open(platform_.get(), *renderSpec_->loaded, comp_->comp, opts_.ownerKey,
                             opts_.softwareOnly ? codec::Policy::Software : opts_.policy);
    if (!st.ok) return st;
  }
  // `Drain` picks the new decoder up on the pump thread.
  std::lock_guard<std::mutex> jl(jobsMu_);
  published_ = source_.decoder;
  publishedInOrder_ = source_.presentationOrder;
  return Status::Ok();
}

Status CompositorRenderer::BuildComposition() {
  if (opts_.composition != nullptr) {
    return BuildSequenceComposition(*opts_.composition);
  }
  const Timeline* tl = opts_.timeline;
  if (tl == nullptr || tl->frameCount() <= 0) {
    return Status::Fail(kErrInvalidArgument, "compositor preview without samples");
  }
  const VideoTrackInfo& t = track_;
  ExportRange whole;
  whole.fromUs = tl->startUs();
  whole.toUs = tl->endUs();
  ExportPlan plan;
  Status st = BuildExportPlan({whole}, tl->startUs(), tl->endUs(), &plan);
  if (!st.ok) return st;
  const int fps = compose::ExportFps(tl, t.nominalFps);
  compose::CompositionInput in;
  int w = 0;
  int h = 0;
  {
    Status fs = compose::MainInput(t, tl, plan, fps, 0, opts_.framing, &in, &w, &h);
    if (!fs.ok) return fs;
  }
  // As the export: the source's colour in the range the decoder delivers, so
  // the colour stage is the identity and the canvas is the export's picture.
  compose::SetOutputColour(t, source_.range, opts_.outputRequest, &in);
  if (!opts_.textsJson.empty()) {
    if (!texts_) texts_ = std::make_unique<compose::text::TextStage>();
    Status ts = texts_->Prepare(opts_.textsJson, platform_.get(), &in);
    if (!ts.ok) return ts;
  }
  auto prepared = compose::Composition::Prepare(in);
  if (!prepared.ok()) return prepared.status;
  auto holder = std::make_unique<CompositionHolder>();
  holder->comp = std::move(prepared.value);
  if (texts_) texts_->Attach(holder->comp, platform_->device(), renderer_.get());
  holder->frames = holder->comp.frameCount();
  compose::OutputFrame f0;
  if (holder->frames > 0 && holder->comp.FrameAt(0, &f0).ok && !f0.blank) {
    holder->firstSource = f0.sourceFrame;
  }
  comp_ = std::move(holder);
  std::lock_guard<std::mutex> jl(jobsMu_);
  readouts_.canvasWidth = comp_->comp.width();
  readouts_.canvasHeight = comp_->comp.height();
  return Status::Ok();
}

Status CompositorRenderer::BuildSequenceComposition(const PreviewCompositionSpec& spec) {
  if (!opts_.entry) {
    return Status::Fail(kErrInvalidArgument, "composition preview without a clip");
  }
  ExportPlan plan;
  Status st = BuildPreviewPlan(*opts_.entry, spec, &plan);
  if (!st.ok) return st;
  const VideoTrackInfo& t = track_;
  const Timeline* tl = opts_.entry->timeline();
  const int fps = compose::ExportFps(tl, t.nominalFps);
  compose::CompositionInput in;
  int w = 0;
  int h = 0;
  // E23: the composition's canvas and looks, as the export takes them.
  st = compose::MainInput(t, tl, plan, fps, 0, spec.framing, &in, &w, &h);
  if (!st.ok) return st;
  compose::SetOutputColour(t, source_.range, opts_.outputRequest, &in);
  auto holder = std::make_unique<CompositionHolder>();
  holder->overlays = std::make_unique<compose::OverlayTextures>();
  holder->overlays->device = platform_->device();
  if (spec.loaded) {
    // E24: the sources' images on the device, the videos' tracks and the layers.
    holder->sources = std::make_unique<SourceTextures>();
    holder->sources->device = platform_->device();
    st = AddLoadedSources(*spec.loaded, w, h, holder->sources.get(), &in);
    if (!st.ok) return st;
    // E25: the looks (overrides, LUTs) as the export applies them; the preview is SDR.
    holder->luts = std::make_unique<compose::LutTextures>(platform_->device());
    st = ApplyLoadedColour(*spec.loaded, holder->luts.get(), &in);
    if (!st.ok) return st;
  }
  if (spec.overlayImages.size() == spec.overlays.size()) {
    for (size_t i = 0; i < spec.overlays.size() && st.ok; ++i) {
      st = compose::UploadOverlayImage(spec.overlays[i], spec.overlayImages[i],
                                       holder->overlays.get(), &in);
    }
  } else {
    st = compose::UploadOverlays(spec.overlays, w, h, holder->overlays.get(), &in);
  }
  if (!st.ok) return st;
  if (!opts_.textsJson.empty()) {
    // E26: the texts of the preview's options, on the output timeline.
    if (!texts_) texts_ = std::make_unique<compose::text::TextStage>();
    Status ts = texts_->Prepare(opts_.textsJson, platform_.get(), &in);
    if (!ts.ok) return ts;
  }
  auto prepared = compose::Composition::Prepare(in);
  if (!prepared.ok()) return prepared.status;
  holder->comp = std::move(prepared.value);
  if (texts_) texts_->Attach(holder->comp, platform_->device(), renderer_.get());
  holder->frames = holder->comp.frameCount();
  // The old composition's overlay textures go once the GPU finished with them.
  if (comp_ && inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
  comp_ = std::move(holder);
  auto published = std::make_shared<const compose::Composition>(comp_->comp);
  std::lock_guard<std::mutex> jl(jobsMu_);
  readouts_.canvasWidth = comp_->comp.width();
  readouts_.canvasHeight = comp_->comp.height();
  publishedComp_ = std::move(published);
  return Status::Ok();
}

namespace {

/** True when two compositions lay out the same output frames (an overlay change does not). */
bool SameTiming(const compose::Composition& a, const compose::Composition& b) {
  if (a.fps() != b.fps() || a.frameCount() != b.frameCount() ||
      a.plan().pieces.size() != b.plan().pieces.size()) {
    return false;
  }
  for (size_t i = 0; i < a.plan().pieces.size(); ++i) {
    const ExportPiece& x = a.plan().pieces[i];
    const ExportPiece& y = b.plan().pieces[i];
    if (x.blank != y.blank || x.blankUs != y.blankUs || x.srcFromUs != y.srcFromUs ||
        x.srcToUs != y.srcToUs || x.outStartUs != y.outStartUs || x.source != y.source) {
      return false;
    }
  }
  // E24: the frames the layers show (a box, an opacity or a border do not change them).
  if (a.sourceCount() != b.sourceCount()) return false;
  for (int k = 1; k < a.sourceCount(); ++k) {
    int64_t af = 0, ap = 0, bf = 0, bp = 0;
    a.SourceSpan(k, &af, &ap);
    b.SourceSpan(k, &bf, &bp);
    if (af != bf || ap != bp) return false;
  }
  // Every output frame: a layer of a few frames that shows other frames of its
  // source falls between the frames of a sample (the decode-ahead would then
  // get frames out of order: "layer decode out of order", a software switch).
  for (int64_t k = 0; k < a.frameCount(); ++k) {
    compose::OutputFrame fa;
    compose::OutputFrame fb;
    if (!a.FrameAt(k, &fa).ok || !b.FrameAt(k, &fb).ok) return false;
    std::vector<compose::SourceFrame> va;
    std::vector<compose::SourceFrame> vb;
    a.VideoFramesFor(fa, &va);
    b.VideoFramesFor(fb, &vb);
    if (va.size() != vb.size()) return false;
    for (size_t i = 0; i < va.size(); ++i) {
      if (va[i].source != vb[i].source || va[i].frame != vb[i].frame) return false;
    }
  }
  return true;
}

}  // namespace

Status CompositorRenderer::RecomposeOnRenderThread(Job& job) {
  if (!platform_ || !job.spec) return Status::Fail(kErrPreviewInvalidState, "not open");
  std::shared_ptr<const compose::Composition> before;
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    before = publishedComp_;
  }
  const bool sourcesChanged = LayerSourcesChanged(*job.spec);
  if (sourcesChanged) {
    // E24: other videos: the pump stopped their decode-aheads (`UpdateComposition`).
    if (inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
    layers_.Close();
    std::lock_guard<std::mutex> jl(jobsMu_);
    job.recompose->tornDown = true;
  }
  Status st = BuildSequenceComposition(*job.spec);
  if (!st.ok) return st;
  renderSpec_ = job.spec;
  if (sourcesChanged && job.spec->loaded && comp_) {
    st = layers_.Open(platform_.get(), *job.spec->loaded, comp_->comp, opts_.ownerKey,
                      opts_.softwareOnly ? codec::Policy::Software : opts_.policy);
    if (!st.ok) return st;
  } else if (sourcesChanged) {
    st = layers_.HoldClip(track_, comp_ ? comp_->comp.frameCount() : 1, opts_.ownerKey);
    if (!st.ok) return st;
  }
  std::lock_guard<std::mutex> jl(jobsMu_);
  readouts_.sourceDecoders = layers_.Describe();
  const bool changed = sourcesChanged || before == nullptr || !SameTiming(*before, *publishedComp_);
  job.recompose->changed = changed;
  if (changed) {
    // The frames handed over meanwhile are of the old frames: the scenes now
    // are the new ones' (and the pump hands no more on until the update ends).
    recomposeChangedTiming_ = true;
    for (auto it = jobs_.begin(); it != jobs_.end();) {
      it = it->kind == JobKind::Frame ? jobs_.erase(it) : std::next(it);
    }
  }
  return Status::Ok();
}

namespace {

/** A compositor condition as the preview reports it (`VIDEO_PREVIEW_*`). */
Status PreviewStatus(const Status& st) {
  if (st.ok) return st;
  if (st.errorCode == kErrInvalidState) return Status::Fail(kErrPreviewInvalidState, st.errorMessage);
  if (st.errorCode == kErrInvalidArgument) {
    return Status::Fail(kErrPreviewInvalidArgument, st.errorMessage);
  }
  return st;
}

}  // namespace

Status CompositorRenderer::UpdateComposition(std::shared_ptr<const PreviewCompositionSpec> spec,
                                             bool* timingChanged, int64_t timeoutUs) {
  if (!spec || opts_.composition == nullptr) {
    return Status::Fail(kErrPreviewInvalidState, "compositor without a composition");
  }
  {
    // Refused before anything stops: only a renderer that cannot run it (X-1).
    std::lock_guard<std::mutex> jl(jobsMu_);
    if (!running_ || stop_) {
      return Status::Fail(kErrPreviewInvalidState, "the preview has no view");
    }
    if (openDone_ && !opened_) {
      return Status::Fail(kErrPreviewInvalidState,
                          "the compositor did not open: " + openStatus_.errorMessage);
    }
    recomposeChangedTiming_ = false;
  }
  auto result = std::make_shared<RecomposeResult>();
  bool stoppedForSources = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    recomposing_ = true;
    if (LayerSourcesChanged(*spec)) {
      // E24: the decoders of other videos change: their decode-aheads stop
      // before the render thread closes those decoders.
      StopSequenceLocked();
      ready_.clear();
      stoppedForSources = true;
    }
  }
  {
    Job j;
    j.kind = JobKind::Recompose;
    j.spec = std::move(spec);
    j.recompose = result;
    std::lock_guard<std::mutex> jl(jobsMu_);
    jobs_.push_back(std::move(j));
    jobsCv_.notify_all();
  }
  bool taken = false;
  {
    // A render thread that does not start the update in time gets it taken
    // back (nothing changed); one it started is waited out.
    std::unique_lock<std::mutex> jl(jobsMu_);
    if (!jobsCv_.wait_for(jl, std::chrono::microseconds(timeoutUs),
                          [&] { return result->done || stop_; })) {
      if (!result->started) {
        for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
          if (it->recompose == result) {
            jobs_.erase(it);
            break;
          }
        }
        taken = true;
      } else {
        jobsCv_.wait(jl, [&] { return result->done || stop_; });
      }
    }
  }
  Status st = Status::Ok();
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    std::lock_guard<std::mutex> jl(jobsMu_);
    recomposing_ = false;
    recomposeChangedTiming_ = false;
    if (taken) {
      st = Status::Fail(kErrPreviewInvalidState, "the preview's render thread is busy");
    } else if (!result->done) {
      st = Status::Fail(kErrPreviewInvalidState, "the preview closed");
    } else {
      st = PreviewStatus(result->status);
      // The layers' feed stopped here (also when the open had not published
      // them yet): the caller restarts it, as for changed frames.
      changed = result->changed || stoppedForSources;
    }
    if (!st.ok) {
      // Torn down (other videos closed, or their feed stopped): no
      // composition plays any more; the preview reports it as its failure.
      if (result->tornDown || stoppedForSources) FailLocked(st);
    } else {
      if (changed) {
        // The old frames stop here; the caller restarts the feed at its time.
        StopSequenceLocked();
        ready_.clear();
      }
      if (publishedComp_ != nullptr) seqComp_ = publishedComp_;
    }
  }
  if (st.ok && timingChanged != nullptr) *timingChanged = changed;
  return st;
}

Status CompositorRenderer::SceneFor(int64_t pres, int64_t ptsUs, compose::Scene* scene) {
  if (pres < 0) {
    return Status::Fail(kErrDecodeFailed, "decoded frame not on the timeline");
  }
  int64_t k = comp_ ? pres - comp_->firstSource : -1;
  if (!comp_ || k < 0 || k >= comp_->frames) {
    // A live clip grew (or was evicted) past the composition.
    Status st = BuildComposition();
    if (!st.ok) return st;
    k = pres - comp_->firstSource;
    if (k < 0 || k >= comp_->frames) {
      return Status::Fail(kErrDecodeFailed, "decoded frame outside the clip");
    }
  }
  compose::OutputFrame f;
  Status st = comp_->comp.FrameAt(k, &f);
  if (!st.ok) return st;
  f.sourceFrame = pres;
  f.sourcePtsUs = ptsUs;
  auto s = comp_->comp.SceneFor(f);
  if (!s.ok()) return s.status;
  *scene = std::move(s.value);
  return Status::Ok();
}

Status CompositorRenderer::PresentOnRenderThread(Job& job) {
  const auto t0 = std::chrono::steady_clock::now();
  compose::GpuDevice* device = platform_->device();
  const bool sequence = job.outIndex >= 0;
  // A clip preview is timed by the decoded frame's pts, a composition by the
  // output time of the frame.
  const int64_t ptsUs = sequence ? job.schedPtsUs : job.frame.ptsUs;
  // The clip's frame shown (a capture reports it): none for a blank or a
  // frame of another source. Read before the binder takes the frame.
  const int64_t srcPtsUs = job.blank ? -1 : job.frame.ptsUs;
  const int64_t pres = job.blank ? -1
                       : sequence ? job.pres
                       : (job.frame.presentationIndex >= 0 ? job.frame.presentationIndex
                          : (opts_.timeline != nullptr ? opts_.timeline->SampleAtPts(ptsUs) : -1));
  // Bind: a one-image source (a SurfaceTexture) answers TRY_AGAIN while its
  // previous image is still read by the GPU. A blank frame has nothing to bind.
  auto releaseParts = [&job]() {
    for (LayerPart& p : job.parts) {
      if (p.ahead) p.ahead->Bound();
      p.ahead.reset();
    }
  };
  if (job.gen != boundGen_) {
    // A flush or seek: the layers' frames bound so far are not the next ones.
    layers_.ResetBindings();
    boundGen_ = job.gen;
  }
  Result<compose::FrameBinding> b;
  if (!job.blank) {
    for (int tries = 0;; ++tries) {
      b = source_.binder(std::move(job.frame));
      if (b.ok() || b.status.errorCode != kErrTryAgain || tries > kBindTries) break;
      inflight_->Collect(*device);
      if (job.gen != renderGen_.load()) {
        if (job.ahead) job.ahead->Bound();
        releaseParts();
        return Status::Ok();  // flushed meanwhile
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    // The decode-ahead may flush its decoder once what it handed out is bound.
    if (job.ahead) job.ahead->Bound();
    if (!b.ok()) {
      releaseParts();
      if (job.gen != renderGen_.load()) return Status::Ok();
      // A binder that stays busy is a GPU that does not finish: the internal TRY_AGAIN never
      // reaches a caller.
      if (b.status.errorCode == kErrTryAgain) {
        return Status::Fail(kErrGpuUnavailable,
                            "the decoder frame stayed busy on the GPU: " + b.status.errorMessage);
      }
      return b.status;
    }
  }
  // E24: the further sources' frames (a frame shown again is bound once).
  for (size_t i = 0; i < job.parts.size(); ++i) {
    Status ps = layers_.Bind(job.parts[i], [&] { inflight_->Collect(*device); });
    if (!ps.ok) {
      for (size_t j = i + 1; j < job.parts.size(); ++j) {
        if (job.parts[j].ahead) job.parts[j].ahead->Bound();
      }
      if (ps.errorCode == kErrTryAgain || job.gen != renderGen_.load()) {
        // Its frame went with an output frame that was not shown: this one is dropped too.
        std::lock_guard<std::mutex> jl(jobsMu_);
        ++droppedRender_;
        return Status::Ok();
      }
      return ps;
    }
  }
  const double bindMs = MsSince(t0);
  auto binding = std::make_shared<compose::FrameBinding>(std::move(b.value));
  compose::Scene scene;
  Status st = Status::Ok();
  if (sequence) {
    compose::OutputFrame of;
    st = comp_->comp.FrameAt(job.outIndex, &of);
    if (!st.ok) return st;
    auto sc = comp_->comp.SceneFor(of);
    if (!sc.ok()) return sc.status;
    scene = std::move(sc.value);
  } else {
    st = SceneFor(pres, ptsUs, &scene);
  }
  if (!st.ok) return st;
  // A clip frame shown as it is (an SDR preview without framing, texts or
  // colour operations): one pass from the decoded image (a SurfaceTexture
  // image, or the planes of a decoded pixel buffer) to the view.
  const bool direct = !sequence && !job.blank &&
                      opts_.outputRequest.range != compose::DynamicRange::KeepHdr &&
                      (binding->external ? binding->externalMode != compose::ExternalMode::Upload
                                         : binding->planeCount == 2) &&
                      compose::Renderer::IsIdentityScene(scene);
  if (direct) {
    auto target = presenter_->BeginFrame(scene.canvas.width, scene.canvas.height);
    if (target.ok()) {
      st = renderer_->DirectToView(scene, *binding, target.value);
      if (!st.ok) return st;
      canvasStale_ = true;
      directScene_ = scene;
      directBinding_ = *binding;
      // The SurfaceTexture keeps its latched image until the next latch, on
      // this thread; its lease must go, or the next frame cannot be latched.
      // A pixel buffer's planes live as long as their lease: it is kept until
      // the next frame is shown, for a capture.
      if (binding->external) directBinding_.lease.reset();
      return FinishPresent(job, binding, target.value, t0, bindMs, ptsUs, srcPtsUs, pres);
    }
    // No view to draw into now: dropped, nothing was recorded for it.
    if (target.status.errorCode == kErrTryAgain) return DropRefusedFrame(job, binding, ptsUs);
    return target.status;
  }
  st = EnsureCanvas(scene);
  if (!st.ok) return st;
  const compose::FrameBinding* bp = binding.get();
  st = renderer_->Render(
      scene,
      [this, bp](const compose::Draw& d) -> const compose::FrameBinding* {
        return d.source.sourceIndex == 0 ? bp
                                         : layers_.Lookup(d.source.sourceIndex, d.source.frameIndex);
      },
      canvas_);
  if (!st.ok) return st;
  auto target = presenter_->BeginFrame(canvas_.width, canvas_.height);
  if (!target.ok()) {
    // A presenter that cannot take a frame now: dropped (the recorded scene is submitted).
    if (target.status.errorCode == kErrTryAgain) return DropRefusedFrame(job, binding, ptsUs);
    return target.status;
  }
  st = renderer_->ToViewRgba(canvas_, target.value);
  if (!st.ok) return st;
  canvasStale_ = false;
  directBinding_ = compose::FrameBinding();
  return FinishPresent(job, binding, target.value, t0, bindMs, ptsUs, srcPtsUs, pres);
}

Status CompositorRenderer::DropRefusedFrame(
    Job& job, const std::shared_ptr<compose::FrameBinding>& binding, int64_t ptsUs) {
  compose::GpuDevice* device = platform_->device();
  auto dropped = device->Submit();
  if (dropped.ok()) {
    inflight_->Hold(dropped.value, binding->lease);
    inflight_->Hold(dropped.value, binding);
    layers_.HoldBindings(inflight_.get(), dropped.value);
  }
  inflight_->Collect(*device);
  std::lock_guard<std::mutex> jl(jobsMu_);
  ++droppedRender_;
  if (job.first) {
    // The pump holds every later frame until the first one after a flush
    // was shown; a dropped first frame would hold them for good (the
    // preview froze after a seek or a start while the app was inactive).
    // It counts as shown: the next frames go to the view once it takes them.
    Event e;
    e.gen = job.gen;
    e.ptsUs = ptsUs;
    e.presentAtNs = job.presentAtNs;
    e.first = true;
    events_.push_back(e);
  }
  return Status::Ok();
}

Status CompositorRenderer::EnsureCanvas(const compose::Scene& scene) {
  if (canvas_.texture != 0 && canvas_.width == scene.canvas.width &&
      canvas_.height == scene.canvas.height) {
    return Status::Ok();
  }
  if (canvas_.texture != 0) renderer_->ReleaseTarget(&canvas_);
  // E25: a 10-bit canvas for an HDR preview, as the export's.
  const compose::TextureFormat fmt = opts_.outputRequest.range == compose::DynamicRange::KeepHdr
                                         ? compose::SelectCanvasFormat(platform_->device()->caps(), 10)
                                         : compose::TextureFormat::Rgba8;
  auto c = renderer_->CreateTarget(scene.canvas.width, scene.canvas.height, fmt);
  if (!c.ok()) return c.status;
  canvas_ = c.value;
  return Status::Ok();
}

Status CompositorRenderer::FinishPresent(Job& job,
                                         const std::shared_ptr<compose::FrameBinding>& binding,
                                         const compose::TargetTexture& view,
                                         std::chrono::steady_clock::time_point t0, double bindMs,
                                         int64_t ptsUs, int64_t srcPtsUs, int64_t pres) {
  compose::GpuDevice* device = platform_->device();
  // A view that ignores presentation timestamps (a TextureView latches the
  // newest buffer when the app draws) shows a frame as soon as it is swapped:
  // two frames swapped within one display frame lose the first. Swap close to
  // the frame's own time instead (the queue holds the next frames meanwhile).
  // A view that presents at the time (iOS) gets the frame at once: held back,
  // it reached the display too late for its vsync.
  if (job.presentAtNs > 0 && !presenter_->PresentsAtTime()) {
    const int64_t wait = job.presentAtNs - kPresentLeadNs - Now();
    if (wait > 0) {
      std::unique_lock<std::mutex> jl(jobsMu_);
      jobsCv_.wait_for(jl, std::chrono::nanoseconds(std::min<int64_t>(wait, kMaxPresentWaitNs)),
                       [&] { return stop_ || job.gen != renderGen_.load(); });
    }
  }
  const auto tSubmit = std::chrono::steady_clock::now();
  compose::FenceValue fence = 0;
  Status st = presenter_->SubmitAndPresent(job.presentAtNs, &fence);
  if (!st.ok) return st;
  inflight_->Hold(fence, binding->lease);
  inflight_->Hold(fence, binding);
  layers_.HoldBindings(inflight_.get(), fence);
  // GPU time: the submission until its fence (the thread has nothing else to do).
  double gpuMs = -1;
  if (device->Wait(fence, 100'000).ok) gpuMs = MsSince(tSubmit);
  inflight_->Collect(*device);
  const double totalMs = MsSince(t0);
  std::lock_guard<std::mutex> jl(jobsMu_);
  if (gpuMs >= 0) PushMean(&gpuMs_, gpuMs);
  PushMean(&renderMs_, totalMs);
  PushMean(&bindMs_, bindMs);
  ++readouts_.presented;
  readouts_.viewWidth = view.width;
  readouts_.viewHeight = view.height;
  lastPtsUs_ = srcPtsUs;
  lastOutPtsUs_ = ptsUs;
  lastIndex_ = pres;
  havePresented_ = true;
  Event e;
  e.gen = job.gen;
  e.ptsUs = ptsUs;
  e.presentAtNs = job.presentAtNs;
  e.first = job.first;
  events_.push_back(e);
  return Status::Ok();
}

void CompositorRenderer::CaptureOnRenderThread(Job& job) {
  Status& st = *job.captureStatus;
  if (opened_ && havePresented_ && canvasStale_) {
    // The last frame went to the view in one pass: draw its canvas now, from
    // the image the SurfaceTexture still holds (the next frame is latched on
    // this thread, after this job).
    st = EnsureCanvas(directScene_);
    if (!st.ok) return;
    const compose::FrameBinding* bp = &directBinding_;
    st = renderer_->Render(
        directScene_, [bp](const compose::Draw&) -> const compose::FrameBinding* { return bp; },
        canvas_);
    if (!st.ok) return;
    canvasStale_ = false;
  }
  if (!opened_ || !havePresented_ || canvas_.texture == 0) {
    st = Status::Fail(kErrPreviewInvalidState, "no frame presented yet");
    return;
  }
  if (canvas_.format != compose::TextureFormat::Rgba8) {
    // E25: an HDR preview's canvas is RGBA16F; captures compare SDR frames.
    st = Status::Fail(kErrPreviewInvalidState,
                      "captureFrame needs dynamicRange 'sdr' (this preview shows HDR)");
    return;
  }
  compose::GpuDevice* device = platform_->device();
  auto rb = device->RequestReadback(canvas_.target, compose::RectI{0, 0, canvas_.width, canvas_.height});
  if (!rb.ok()) {
    st = rb.status;
    return;
  }
  auto fence = device->Submit();
  if (!fence.ok()) {
    st = fence.status;
    return;
  }
  st = device->Wait(fence.value, 2'000'000);
  if (!st.ok) return;
  job.capture->width = canvas_.width;
  job.capture->height = canvas_.height;
  job.capture->rgba.resize(static_cast<size_t>(canvas_.width) * canvas_.height * 4);
  st = device->ReadPixels(rb.value, job.capture->rgba.data(), static_cast<size_t>(canvas_.width) * 4);
  std::lock_guard<std::mutex> jl(jobsMu_);
  job.capture->ptsUs = lastPtsUs_;
  job.capture->outPtsUs = lastOutPtsUs_;
  job.capture->frameIndex = lastIndex_;
}

void CompositorRenderer::CloseOnRenderThread() {
  if (platform_ && inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
  // The frame kept for a capture goes with its decoder and before the device.
  directBinding_ = compose::FrameBinding();
  canvasStale_ = false;
  // The pump thread no longer calls the decoder: `Close` stopped feeding first.
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    published_.reset();
  }
  if (source_.decoder) source_.decoder->Close();
  source_ = compose::GpuSourceDecoder();
  lease_.Reset();
  layers_.Close();
  comp_.reset();
  if (renderer_ && canvas_.texture != 0) renderer_->ReleaseTarget(&canvas_);
  canvas_ = compose::TargetTexture();
  // The window goes back before the device: its producer disconnects here.
  if (presenter_) presenter_->Close();
  presenter_.reset();
  texts_.reset();
  renderer_.reset();
  inflight_.reset();
  platform_.reset();
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
