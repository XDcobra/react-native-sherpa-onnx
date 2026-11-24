#include "preview/CompositorRenderer.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecSelector.h"
#include "compose/ColorStage.h"
#include "compose/FrameLifetime.h"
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
    decoder_.reset();
    ready_.clear();
    displayByPts_.clear();
    firstQueued_ = firstSeen_ = false;
    eosWanted_ = eosSignaled_ = eosFired_ = flushAfterEos_ = false;
    failed_ = failReported_ = false;
    failure_ = Status::Ok();
    watchdog_ = SilenceWatchdog(opts_.silenceTimeoutNs);
  }
  if (!opts_.makePresenter) {
    return Status::Fail(kErrPreviewRenderFailed, "compositor preview without a view");
  }
  {
    std::lock_guard<std::mutex> lock(jobsMu_);
    stop_ = false;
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
  // feed if the frames are counted here (as the legacy FFmpeg renderer does).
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
  ready_.clear();  // their decoder buffers go back unshown
  watchdog_.OnFlush();
  // A compositor that failed for good (no GPU, no view) says so again after
  // the player's retry seek, so the player reaches its error state.
  if (failed_) failReported_ = false;
  const bool afterEos = eosSignaled_;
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
  }
  if (!decoder_) return;
  if (afterEos) {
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
  (void)decoder_->Flush();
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

void CompositorRenderer::FailLocked(Status st) {
  if (failed_) return;
  failed_ = true;
  failure_ = std::move(st);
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
  std::function<void(uint64_t)> eosCb;
  std::function<void(Status)> failCb;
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
      for (auto& e : events_) {
        if (e.gen == gen_) events.push_back(e);
      }
      events_.clear();
    }
    if (failed_ && !failReported_) {
      failReported_ = true;
      fail = failure_;
      failCb = onFailed;
    }
    if (decoder_ && !failed_) {
      // Decoded frames, up to the queue depth (deeper for a decode-order decoder).
      const bool gotOutput = PullLocked(readyDepth_);
      if (!gotOutput && watchdog_.Silent(Now())) {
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
      // on that event first (the legacy renderers release one frame per
      // Drain and report it at its end, the same order).
      bool firstNow = false;
      for (const auto& e : events) firstNow = firstNow || e.first;
      if (firstNow) firstSeen_ = true;
      const bool holdForFirst = firstQueued_ && (!firstSeen_ || firstNow);
      // One decision per frame, the legacy renderers' rules.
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
          ready_.pop_front();
          continue;
        }
        if (behind) {
          // Came out after a later frame was shown: showing it now would step back.
          ++dropped_;
          ++stats_.dropped;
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
          const auto d = FrameScheduler::Decide(head.frame.ptsUs, clockUs, nowNs, vs, 33333);
          if (d.decision == FrameDecision::Wait) {
            expectedNext_ = waitingExpected;
            break;
          }
          if (d.decision == FrameDecision::Drop) {
            ++dropped_;
            ++stats_.dropped;
            ready_.pop_front();
            continue;
          }
          job.presentAtNs = opts_.vsync ? opts_.vsync->PresentTimeFor(d.releaseAtNs) : d.releaseAtNs;
        }
        const bool first = job.first;
        job.frame = std::move(head.frame);
        ready_.pop_front();
        EnqueueJob(std::move(job));
        // Nothing after the first frame until the player has seen it shown.
        if (first) break;
      }
      if (eosWanted_ && !eosSignaled_) (void)TrySignalEndLocked();
      // The end: every frame fed came out and was shown (or a decoder that
      // drops frames stayed quiet for a second after the end of input).
      if (eosSignaled_ && !eosFired_ && ready_.empty()) {
        bool idle = false;
        {
          std::lock_guard<std::mutex> jl(jobsMu_);
          idle = !busy_ && std::none_of(jobs_.begin(), jobs_.end(),
                                        [](const Job& j) { return j.kind == JobKind::Frame; });
        }
        if (idle && (displayByPts_.empty() || Now() - lastOutputNs_ > kEosOutputQuietNs)) {
          eosFired_ = true;
          fireEos = true;
          eosGen = gen_;
          eosCb = onEos;
        }
      }
    }
    for (const auto& e : events) {
      ++stats_.rendered;
      stats_.avOffsetMsMean = stats_.avOffsetMsMean * 0.9 + (e.ptsUs - clockUs) / 10000.0;
      if (e.first) firstCb = onFirstFrameShown;
    }
    if (!events.empty()) frameCb = onFrameShown;
  }
  // Callbacks without the locks: a loop seek flushes this renderer.
  if (failCb) failCb(fail);
  for (const auto& e : events) {
    if (e.first && firstCb) firstCb(e.gen, e.ptsUs);
    if (frameCb) frameCb(e.gen, e.ptsUs);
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
    const int64_t now = Now();
    int64_t n = 0;
    for (int64_t t : presentTimes_) n += now - t <= 1'000'000'000LL ? 1 : 0;
    r.fps = static_cast<double>(n);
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
    if (!thread_.joinable() || stop_) {
      return Status::Fail(kErrInvalidState, "the preview has no view");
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
    decoder_.reset();
    ready_.clear();
  }
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    stop_ = true;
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
      Status st = ReopenDecoderOnRenderThread();
      std::lock_guard<std::mutex> jl(jobsMu_);
      if (!st.ok && renderFailure_.ok) renderFailure_ = st;
    }
    {
      std::lock_guard<std::mutex> jl(jobsMu_);
      busy_ = false;
      if (job.kind == JobKind::Reopen) reopening_ = false;
      if (job.kind == JobKind::Capture && job.captureDone) *job.captureDone = true;
      jobsCv_.notify_all();
    }
  }
  CloseOnRenderThread();
  std::lock_guard<std::mutex> jl(jobsMu_);
  // Captures that never ran.
  for (auto& j : jobs_) {
    if (j.kind == JobKind::Capture && j.captureDone) {
      *j.captureStatus = Status::Fail(kErrInvalidState, "the preview closed");
      *j.captureDone = true;
    }
  }
  jobs_.clear();
  jobsCv_.notify_all();
}

Status CompositorRenderer::OpenOnRenderThread() {
  auto created = opts_.makePlatform();
  if (!created.ok()) return created.status;
  platform_ = std::move(created.value);
  compose::GpuDevice* device = platform_->device();
  renderer_ = std::make_unique<compose::Renderer>(device);
  inflight_ = std::make_unique<compose::InFlightFrames>();
  auto pres = opts_.makePresenter(device);
  if (!pres.ok()) return pres.status;
  presenter_ = std::move(pres.value);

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
  if (opts_.zeroCopyOnly && source_.path == "upload") {
    // Auto: frames that reach the GPU through a CPU copy and a plane upload
    // play slower here than on the legacy renderer (measured), which takes them.
    VIDEO_LOGI("video.preview compositor: decoder %s needs the upload path; legacy renderer",
               decision_.provider.c_str());
    if (source_.decoder) source_.decoder->Close();
    source_ = compose::GpuSourceDecoder();
    lease_.Reset();
    return Status::Fail(kErrGpuUnavailable,
                        "auto renderer: decoded frames would reach the GPU through an upload");
  }
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    readouts_.gpu = platform_->description();
    readouts_.decoder = decision_.provider.empty() ? "factory" : decision_.provider;
    readouts_.decodePath = source_.path;
    readouts_.decodersInUse = 1;
    readouts_.fellBack = opts_.softwareOnly;
  }
  VIDEO_LOGI("video.preview compositor %s decoder=%s path=%s range=%s",
             platform_->description().c_str(), decision_.provider.c_str(), source_.path.c_str(),
             source_.range == ColorRange::Full ? "full" : "limited");
  Status st = BuildComposition();
  if (!st.ok) return st;
  std::lock_guard<std::mutex> jl(jobsMu_);
  published_ = source_.decoder;
  publishedInOrder_ = source_.presentationOrder;
  return Status::Ok();
}

Status CompositorRenderer::ReopenDecoderOnRenderThread() {
  if (!platform_) return Status::Fail(kErrInvalidState, "not open");
  const VideoTrackInfo& track = track_;
  if (inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
  if (source_.decoder) source_.decoder->Close();
  source_ = compose::GpuSourceDecoder();
  auto opened = platform_->OpenDecoder(decision_.provider, track);
  if (!opened.ok()) return opened.status;
  source_ = std::move(opened.value);
  // `Drain` picks the new decoder up on the pump thread.
  std::lock_guard<std::mutex> jl(jobsMu_);
  published_ = source_.decoder;
  publishedInOrder_ = source_.presentationOrder;
  return Status::Ok();
}

Status CompositorRenderer::BuildComposition() {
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
  compose::SnapPlanToFrames(tl, fps, &plan);
  compose::CompositionInput in;
  in.plan = plan;
  in.main.timeline = tl;
  in.main.width = t.codedWidth;
  in.main.height = t.codedHeight;
  in.main.displayWidth = t.displayWidth;
  in.main.displayHeight = t.displayHeight;
  in.main.transform = t.transform;
  in.main.nominalFps = t.nominalFps;
  in.fps = fps;
  in.maxSide = 0;
  {
    compose::FramingSpec spec;
    st = compose::ParseFraming(opts_.framing, plan.pieces.size(), &spec);
    if (!st.ok) return st;
    in.canvas = spec.canvas;
    in.looks = spec.looks;
  }
  // As the export: the source's colour in the range the decoder delivers, so
  // the colour stage is the identity and the canvas is the export's picture.
  compose::OutputColor out = compose::OutputColorForExport(t, source_.range, true);
  compose::CompleteOutputTag(&out);
  in.output = out;
  in.main.color = compose::SourceColorForTrack(t, source_.range);
  in.main.color.bitDepth = t.bitDepth > 8 ? t.bitDepth : 8;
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
  const int64_t ptsUs = job.frame.ptsUs;
  const int64_t pres = job.frame.presentationIndex >= 0 ? job.frame.presentationIndex
                                                        : opts_.timeline->SampleAtPts(ptsUs);
  // Bind: a one-image source (a SurfaceTexture) answers TRY_AGAIN while its
  // previous image is still read by the GPU.
  Result<compose::FrameBinding> b;
  for (int tries = 0;; ++tries) {
    b = source_.binder(std::move(job.frame));
    if (b.ok() || b.status.errorCode != kErrTryAgain || tries > kBindTries) break;
    inflight_->Collect(*device);
    if (job.gen != renderGen_.load()) return Status::Ok();  // flushed meanwhile
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  if (!b.ok()) {
    if (job.gen != renderGen_.load()) return Status::Ok();
    return b.status;
  }
  const double bindMs = MsSince(t0);
  auto binding = std::make_shared<compose::FrameBinding>(std::move(b.value));
  compose::Scene scene;
  Status st = SceneFor(pres, ptsUs, &scene);
  if (!st.ok) return st;
  if (canvas_.texture == 0 || canvas_.width != scene.canvas.width ||
      canvas_.height != scene.canvas.height) {
    if (canvas_.texture != 0) renderer_->ReleaseTarget(&canvas_);
    auto c = renderer_->CreateTarget(scene.canvas.width, scene.canvas.height,
                                     compose::TextureFormat::Rgba8);
    if (!c.ok()) return c.status;
    canvas_ = c.value;
  }
  const compose::FrameBinding* bp = binding.get();
  st = renderer_->Render(scene, [bp](const compose::Draw&) { return bp; }, canvas_);
  if (!st.ok) return st;
  auto target = presenter_->BeginFrame(canvas_.width, canvas_.height);
  if (!target.ok()) {
    // A presenter that cannot take a frame now (iOS in the background): dropped.
    if (target.status.errorCode == kErrTryAgain) {
      std::lock_guard<std::mutex> jl(jobsMu_);
      ++droppedRender_;
      return Status::Ok();
    }
    return target.status;
  }
  st = renderer_->ToViewRgba(canvas_, target.value);
  if (!st.ok) return st;
  const auto tSubmit = std::chrono::steady_clock::now();
  compose::FenceValue fence = 0;
  st = presenter_->SubmitAndPresent(job.presentAtNs, &fence);
  if (!st.ok) return st;
  inflight_->Hold(fence, binding->lease);
  inflight_->Hold(fence, binding);
  // GPU time: the submission until its fence (the thread has nothing else to do).
  double gpuMs = -1;
  if (device->Wait(fence, 100'000).ok) gpuMs = MsSince(tSubmit);
  inflight_->Collect(*device);
  const double totalMs = MsSince(t0);
  std::lock_guard<std::mutex> jl(jobsMu_);
  if (gpuMs >= 0) PushMean(&gpuMs_, gpuMs);
  PushMean(&renderMs_, totalMs);
  PushMean(&bindMs_, bindMs);
  const int64_t now = Now();
  presentTimes_.push_back(now);
  while (!presentTimes_.empty() && now - presentTimes_.front() > 1'000'000'000LL) {
    presentTimes_.pop_front();
  }
  ++readouts_.presented;
  readouts_.viewWidth = target.value.width;
  readouts_.viewHeight = target.value.height;
  lastPtsUs_ = ptsUs;
  lastIndex_ = pres;
  havePresented_ = true;
  Event e;
  e.gen = job.gen;
  e.ptsUs = ptsUs;
  e.first = job.first;
  events_.push_back(e);
  return Status::Ok();
}

void CompositorRenderer::CaptureOnRenderThread(Job& job) {
  Status& st = *job.captureStatus;
  if (!opened_ || !havePresented_ || canvas_.texture == 0) {
    st = Status::Fail(kErrInvalidState, "no frame presented yet");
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
  job.capture->frameIndex = lastIndex_;
}

void CompositorRenderer::CloseOnRenderThread() {
  if (platform_ && inflight_) (void)inflight_->Drain(*platform_->device(), 1'000'000);
  // The pump thread no longer calls the decoder: `Close` stopped feeding first.
  {
    std::lock_guard<std::mutex> jl(jobsMu_);
    published_.reset();
  }
  if (source_.decoder) source_.decoder->Close();
  source_ = compose::GpuSourceDecoder();
  lease_.Reset();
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
