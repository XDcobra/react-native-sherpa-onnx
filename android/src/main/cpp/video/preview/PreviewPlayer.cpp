#include "preview/PreviewPlayer.h"

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecRuntime.h"
#include "core/Timeline.h"
#include "core/Uuid.h"
#include "image/ImageRegistry.h"
#include "compose/GpuExportPlatform.h"
#include "compose/SceneBuilder.h"
#include "preview/CompositorRenderer.h"
#include "preview/LayerSources.h"
#include "preview/SurfaceHandOver.h"
#include "mix/AudioMixer.h"
#include "mix/MixBridge.h"
#include "VideoRegistry.h"

#ifdef __ANDROID__
#include "platform/android/EglPreviewPresenter.h"
#include "platform/android/FfmpegSurfaceRenderer.h"
#include "platform/android/MediaCodecSurfaceRenderer.h"
#include <android/native_window.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <sstream>

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

// The output says when the platform dropped what it held (on its own thread);
// the next pump restarts it (HandleOutputReset).
void WatchOutputReset(IAudioRenderer* r, std::atomic<bool>* pending) {
  if (r != nullptr) r->onOutputReset = [pending] { pending->store(true); };
}

/** Close the renderer that holds the view and drop it (`CloseHeld` of the shared slot). */
void CloseHeld(std::shared_ptr<IVideoRenderer>& slot) {
  if (slot) {
    slot->Close();
    slot.reset();
  }
}

/** `s` as the body of a JSON string. */
std::string JsonEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (const char c : s) {
    switch (c) {
      case '"':
        o += "\\\"";
        break;
      case '\\':
        o += "\\\\";
        break;
      case '\n':
        o += "\\n";
        break;
      case '\r':
        o += "\\r";
        break;
      case '\t':
        o += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
          o += buf;
        } else {
          o += c;
        }
    }
  }
  return o;
}

/** The documented `audioUnavailable.reason` of an audio failure code. */
const char* AudioUnavailableReason(const std::string& code) {
  if (code == kErrNoAudioTrack) return "absent";
  if (code == kErrAudioCodecUnsupported) return "unsupportedCodec";
  if (code == kErrAudioDecodeFailed) return "decodeFailed";
  return "outputFailed";
}

std::string AudioStatusJson(const PreviewPlayer& p, const VideoBufferInfo& info) {
  const auto d = p.state().audioDecision;
  if (d == AudioDecision::Off || p.state().audioOff) {
    return "{\"status\":\"off\"}";
  }
  if (d == AudioDecision::Absent) {
    return "{\"status\":\"unavailable\",\"reason\":\"absent\","
           "\"code\":\"VIDEO_NO_AUDIO_TRACK\",\"codec\":null}";
  }
  if (d == AudioDecision::Unsupported) {
    std::string codec = "null";
    if (info.audio) {
      codec = std::string("\"") +
              (info.audio->codecName.empty()
                   ? AudioCodecName(info.audio->codec)
                   : info.audio->codecName) +
              "\"";
    }
    return "{\"status\":\"unavailable\",\"reason\":\"unsupportedCodec\","
           "\"code\":\"VIDEO_AUDIO_CODEC_UNSUPPORTED\",\"codec\":" +
           codec + "}";
  }
  std::string codec = "unknown";
  int sr = 0, ch = 0;
  if (info.audio) {
    codec = info.audio->codecName.empty() ? AudioCodecName(info.audio->codec)
                                          : info.audio->codecName;
    sr = info.audio->sampleRate;
    ch = info.audio->channels;
  }
  if (!p.audioFailure().empty()) {
    // The output (or the decoder) failed while the preview ran: as the
    // audioUnavailable event said.
    return "{\"status\":\"unavailable\",\"reason\":\"" +
           std::string(AudioUnavailableReason(p.audioFailure())) +
           "\",\"code\":\"" + JsonEscape(p.audioFailure()) +
           "\",\"codec\":\"" + JsonEscape(codec) + "\"}";
  }
  if (!p.audioInterruption().empty()) {
    return "{\"status\":\"interrupted\",\"reason\":\"" +
           JsonEscape(p.audioInterruption()) + "\"}";
  }
  const char* st = p.muted() ? "muted" : "playing";
  std::ostringstream o;
  o << "{\"status\":\"" << st << "\",\"codec\":\"" << codec
    << "\",\"sampleRate\":" << sr << ",\"channels\":" << ch << "}";
  return o.str();
}

}  // namespace

PreviewPlayer::PreviewPlayer(std::string id, std::shared_ptr<VideoEntry> entry,
                             PreviewPlayerOptions opts)
    : id_(std::move(id)), entry_(std::move(entry)), opts_(std::move(opts)) {
  state_.audioRequired = opts_.controller.audioRequired;
  state_.audioOff = opts_.controller.audioOff;
  state_.loop = opts_.controller.loop;
  desiredLoop_.store(opts_.controller.loop);
  state_.pauseOnBackground = opts_.controller.pauseOnBackground;
  state_.isLive = opts_.controller.isLive;
  state_.liveTargetLatencyUs = opts_.controller.liveTargetLatencyUs;
  state_.liveMaxLatencyUs = opts_.controller.liveMaxLatencyUs;
  state_.audioDecision = opts_.audioDecision;
  state_.noAudio = opts_.audioDecision != AudioDecision::Track;
  state_.audioPlayable = opts_.audioDecision == AudioDecision::Track;
  volume_ = opts_.volume;
  muted_ = opts_.muted;
  live_ = std::dynamic_pointer_cast<LiveVideoEntry>(entry_);
  if (entry_) {
    auto info = entry_->Info();
    state_.isRecording = info.state == VideoBufferState::Recording;
    state_.seekableStartUs = info.seekableRange.startUs;
    state_.seekableEndUs = info.seekableRange.endUs;
    state_.liveEdgeUs = info.liveEdgeUs;
  }
  // The create options say where it starts; the view's attach seeks there.
  bool following = false;
  state_.positionUs =
      PlaybackController::StartPosition(state_, opts_.controller, &following);
  state_.atLiveEdge = following;
  clock_ = std::make_unique<MonotonicClock>();
}

void PreviewPlayer::SetTimeSource(TimeSource now) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  now_ = std::move(now);
  clock_ = std::make_unique<MonotonicClock>(now_);
}

PreviewPlayer::~PreviewPlayer() {
  StopPump();
  FailSeeks(Status::Fail(kErrPreviewDestroyed, "destroyed"));
#ifdef __ANDROID__
  // Close the renderer before the window goes: its producer must disconnect.
  vfeed_.reset();
  video_ = nullptr;
  ownedVideo_.reset();
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
#endif
}

int64_t PreviewPlayer::NowNs() const {
  return now_ ? now_() : HostMonotonicNs();
}

HandleResult PreviewPlayer::Post(const PreviewInput& input, int64_t nowMediaUs,
                                 int64_t nowNs) {
  // The pump acts on what this input changes as soon as the player's lock is free.
  WakePump();
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (input.kind == PreviewInputKind::Play && !videoUnavailable_.ok &&
      state_.state == PreviewState::Error) {
    VIDEO_LOGW("video.preview.reject id=%s input=play code=%s msg=%s", id_.c_str(),
               videoUnavailable_.errorCode.c_str(), videoUnavailable_.errorMessage.c_str());
    HandleResult unavailable;
    unavailable.state = state_;
    unavailable.status = videoUnavailable_;
    return unavailable;
  }
  if (input.kind == PreviewInputKind::Play && pendingVideo_ && !videoBusy_.ok) {
    // The view waits for a display decoder: one more try (another preview
    // may have let one go), then play() says why there is no picture.
    lastBusyTryNs_ = 0;
    AttachWaitingVideo();
    if (pendingVideo_ && !videoBusy_.ok) {
      VIDEO_LOGW("video.preview.reject id=%s input=play code=%s msg=%s", id_.c_str(),
                 videoBusy_.errorCode.c_str(), videoBusy_.errorMessage.c_str());
      HandleResult busy;
      busy.state = state_;
      busy.status = videoBusy_;
      return busy;
    }
  }
  // Apply the latest setLoop even if it raced with this Post (JS can enable
  // loop while Playing; the pump may already be inside Handle/EOS).
  state_.loop = desiredLoop_.load();
  state_.noVideoRenderer = video_ == nullptr;
  PreviewInput resolved = input;
  if (input.kind == PreviewInputKind::StepFrame && !input.hasTarget) {
    int64_t targetUs = 0;
    if (!StepTarget(input.stepDir, nowMediaUs, &targetUs)) {
      HandleResult edge;
      edge.state = state_;
      return edge;
    }
    resolved.tUs = targetUs;
    resolved.hasTarget = true;
  }
  auto r = PlaybackController::Handle(state_, resolved, nowMediaUs, nowNs);
  if (r.status.ok) {
    const PreviewState prev = state_.state;
    r.state.loop = desiredLoop_.load();
    state_ = r.state;
    if (input.kind == PreviewInputKind::Play) audioInterruption_.clear();
    ExecuteEffects(r.effects);
    if (prev != state_.state) {
      if (state_.state == PreviewState::Buffering ||
          prev == PreviewState::Buffering) {
        VIDEO_LOGI("video.preview.live %s id=%s positionUs=%lld edgeUs=%lld",
                   state_.state == PreviewState::Buffering ? "buffering"
                                                           : "buffering_end",
                   id_.c_str(), static_cast<long long>(state_.positionUs),
                   static_cast<long long>(live_ ? live_->LiveEdgeUs() : 0));
      }
      std::ostringstream j;
      j << "{\"state\":\"" << PreviewStateName(state_.state)
        << "\",\"previousState\":\"" << PreviewStateName(prev)
        << "\",\"positionUs\":" << state_.positionUs << "}";
      Emit("stateChanged", j.str());
    }
    if (state_.state == PreviewState::Released) {
      FailSeeks(Status::Fail(kErrPreviewDestroyed, "destroyed"));
      pendingVideo_ = nullptr;
      videoBusy_ = Status::Ok();
      // A released preview shows nothing more: its display decoder and slot
      // go now (a view waiting for one takes it), not when the last
      // reference to the player goes.
      vfeed_.reset();
      video_ = nullptr;
      CloseHeld(ownedVideo_);
      usingCompositor_ = false;
      displayLease_.Reset();
    }
  } else {
    VIDEO_LOGW("video.preview.reject id=%s input=%s state=%s code=%s msg=%s",
               id_.c_str(), PreviewInputKindName(input.kind),
               PreviewStateName(state_.state), r.status.errorCode.c_str(),
               r.status.errorMessage.c_str());
  }
  return r;
}

void PreviewPlayer::SetClock(std::unique_ptr<IPlaybackClock> clock) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  clock_ = std::move(clock);
  if (clock_ && clockRate_ > 0) clock_->SetRate(clockRate_, state_.positionUs);
}

void PreviewPlayer::SetAudioRenderer(IAudioRenderer* r) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (r != audio_) afeed_.reset();
  audio_ = r;
  WatchOutputReset(audio_, &outputResetPending_);
  NotifyAudible();
}

void PreviewPlayer::TakeAudioRenderer(std::unique_ptr<IAudioRenderer> r) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  // The feeder holds the old output: it goes before that output does.
  afeed_.reset();
  ownedAudio_ = std::move(r);
  audio_ = ownedAudio_.get();
  WatchOutputReset(audio_, &outputResetPending_);
  NotifyAudible();
}

bool PreviewPlayer::StepTarget(int direction, int64_t fromUs,
                               int64_t* targetUs) const {
  bool atEdge = false;
  *targetUs = direction < 0 ? fromUs - 1 : fromUs + 1;
  const Timeline* tl = entry_ ? entry_->timeline() : nullptr;
  if (timing_) {
    // A composition steps over its output frames (blanks included), from
    // the frame shown at the position: the last one that started at or
    // before it (`FrameNear` is the nearest one, a frame ahead past a
    // frame's middle).
    compose::OutputFrame cur;
    bool found = timing_->FrameNear(fromUs, &cur).ok;
    if (found && cur.outPtsUs > fromUs && cur.index > 0) {
      found = timing_->FrameAt(cur.index - 1, &cur).ok;
    }
    if (found) {
      const int64_t idx = cur.index + direction;
      compose::OutputFrame next;
      if (idx < 0 || idx >= timing_->frameCount() || !timing_->FrameAt(idx, &next).ok) {
        atEdge = true;
      } else {
        *targetUs = next.outPtsUs;
      }
    }
  } else if (tl) {
    // The neighbor and its pts from one look (a live timeline moves).
    int64_t pts = 0;
    if (tl->NeighborPts(fromUs, direction, &pts, &atEdge)) {
      *targetUs = pts;
    }
  }
  return !atEdge;
}

PreviewSeekOutcome PreviewPlayer::RunSeek(const PreviewInput& in, SeekDone done) {
  // The seek the command starts takes this completion (StartFeed); a newer
  // command settles it `superseded`, the frame it shows `completed` / `clamped`.
  auto settledNow = std::make_shared<std::optional<PreviewSeekOutcome>>();
  incomingSeek_ = [settledNow, done = std::move(done)](const PreviewSeekOutcome& o) {
    *settledNow = o;
    if (done) done(o);
  };
  PreviewSeekOutcome out;
  out.status = Post(in, state_.positionUs, NowNs()).status;
  // Not taken: the command was rejected.
  incomingSeek_ = nullptr;
  if (!out.status.ok) return out;
  if (settledNow->has_value()) return **settledNow;
  out.settled = false;
  out.requestedUs = state_.seekRequestedUs;
  out.actualUs = state_.positionUs;
  return out;
}

void PreviewPlayer::FailSeeks(const Status& st) {
  PreviewSeekOutcome failed;
  failed.status = st;
  SeekDone running = std::move(pendingSeek_);
  pendingSeek_ = nullptr;
  SeekDone starting = std::move(incomingSeek_);
  incomingSeek_ = nullptr;
  if (running) running(failed);
  if (starting) starting(failed);
}

PreviewSeekOutcome PreviewPlayer::SeekTo(int64_t tUs, SeekMode mode,
                                         SeekDone done) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.mode = mode;
  in.tUs = tUs;
  return RunSeek(in, std::move(done));
}

PreviewSeekOutcome PreviewPlayer::SeekBy(int64_t deltaUs, SeekMode mode,
                                         SeekDone done) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.mode = mode;
  // The request is the target (the position plus the delta).
  in.tUs = state_.positionUs + deltaUs;
  return RunSeek(in, std::move(done));
}

PreviewSeekOutcome PreviewPlayer::StepFrame(int direction, SeekDone done) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  PreviewInput in;
  in.kind = PreviewInputKind::StepFrame;
  in.stepDir = direction < 0 ? -1 : 1;
  int64_t targetUs = 0;
  if (!StepTarget(in.stepDir, state_.positionUs, &targetUs)) {
    // No frame further that way: the picture stays.
    PreviewSeekOutcome out;
    out.requestedUs = state_.positionUs;
    out.actualUs = state_.positionUs;
    if (done) done(out);
    return out;
  }
  in.tUs = targetUs;
  in.hasTarget = true;
  return RunSeek(in, std::move(done));
}

PreviewSeekOutcome PreviewPlayer::SeekToLiveEdge(SeekDone done) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  PreviewInput in;
  in.kind = PreviewInputKind::SeekLiveEdge;
  return RunSeek(in, std::move(done));
}

void PreviewPlayer::Emit(const std::string& type, const std::string& json) {
  PreviewRegistry::Instance().Emit(type, id_, json);
}

void PreviewPlayer::EmitProgress(bool force) {
  const int64_t posUs = state_.positionUs;
  const int intervalMs =
      opts_.progressIntervalMs < 50
          ? 50
          : (opts_.progressIntervalMs > 5000 ? 5000 : opts_.progressIntervalMs);
  const int64_t intervalNs = static_cast<int64_t>(intervalMs) * 1'000'000LL;
  const int64_t nowNs = NowNs();
  if (!force) {
    if (posUs == lastEmittedPosUs_) return;
    if (lastProgressEmitNs_ > 0 && nowNs - lastProgressEmitNs_ < intervalNs) {
      return;
    }
  }
  lastEmittedPosUs_ = posUs;
  lastProgressEmitNs_ = nowNs;
  const int64_t wallMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  std::ostringstream j;
  j << "{\"positionUs\":" << posUs << ",\"seekableRange\":{\"startUs\":"
    << state_.seekableStartUs << ",\"endUs\":" << state_.seekableEndUs
    << "},\"liveEdgeUs\":";
  if (state_.isLive) {
    // The buffer's edge now, at `nativeTimestampMs` like the position (the
    // controller's copy is up to 100 ms older): smoothPosition moves both on
    // from there.
    j << (live_ ? live_->LiveEdgeUs() : state_.liveEdgeUs);
  } else {
    j << "null";
  }
  j << ",\"nativeTimestampMs\":" << wallMs << "}";
  Emit("progress", j.str());
}

void PreviewPlayer::RefreshLive(int64_t clockUs) {
  if (!state_.isLive || !entry_) return;
  const PreviewState st = state_.state;
  if (st == PreviewState::Idle || st == PreviewState::Error ||
      st == PreviewState::Released) {
    return;
  }
  const int64_t now = NowNs();
  constexpr int64_t kLiveRefreshNs = 100'000'000;
  if (lastLiveRefreshNs_ != 0 && now - lastLiveRefreshNs_ < kLiveRefreshNs) {
    return;
  }
  lastLiveRefreshNs_ = now;
  const VideoBufferInfo info = entry_->Info();
  const bool wasRecording = state_.isRecording;
  PreviewInput in;
  in.kind = PreviewInputKind::LiveUpdate;
  in.range = info.seekableRange;
  in.tUs = info.liveEdgeUs;
  Post(in, clockUs, now);
  if (wasRecording && info.state != VideoBufferState::Recording) {
    PreviewInput fin;
    fin.kind = PreviewInputKind::BufferFinished;
    fin.tUs = info.seekableRange.endUs;
    Post(fin, state_.positionUs, now);
  }
}

void PreviewPlayer::CheckLiveData(int64_t clockUs) {
  if (!live_ || !state_.isLive) return;
  if (state_.isRecording && live_->state() != VideoBufferState::Recording) {
    // The buffer finished since the last refresh: the controller learns it
    // now, not up to 100 ms later. In between, a held preview went playing
    // (the buffer's own state said there is no more to wait for) and straight
    // back to holding (the controller's said it still records), pump after
    // pump, and an end reached in a held moment was lost.
    lastLiveRefreshNs_ = 0;
    RefreshLive(clockUs);
  }
  // How much must be buffered past the clock before a held preview plays on.
  constexpr int64_t kResumeAheadUs = 300'000;
  const PreviewState st = state_.state;
  if (st == PreviewState::Playing && state_.isRecording) {
    // The newest frame the producer delivered is due (or there is none yet):
    // hold instead of running ahead of the data. Its time, not the edge (where
    // it ends): a clock that follows the sound stops where the sound ends,
    // which can be just short of the edge.
    const int64_t edgeUs = live_->LiveEdgeUs();
    if (clockUs >= live_->NewestFramePtsUs()) {
      PreviewInput in;
      in.kind = PreviewInputKind::DataStarved;
      Post(in, std::max<int64_t>(std::min(clockUs, edgeUs), 0), NowNs());
      return;
    }
  }
  if (st == PreviewState::Buffering) {
    const int64_t edgeUs = live_->LiveEdgeUs();
    if (!state_.isRecording ||
        live_->state() != VideoBufferState::Recording ||
        edgeUs - state_.positionUs >= kResumeAheadUs) {
      PreviewInput in;
      in.kind = PreviewInputKind::DataAvailable;
      Post(in, state_.positionUs, NowNs());
    }
    return;
  }
  // The ring dropped what the playhead needs: the next packet the feeder wants
  // (playing), or the frame a held preview stands on.
  bool evicted = vfeed_ && vfeed_->evicted();
  TimeRange range = live_->SeekableRangeUs();
  if (!evicted && (st == PreviewState::Paused || st == PreviewState::Ready)) {
    evicted = range.endUs > range.startUs && state_.positionUs < range.startUs;
  }
  if (evicted && st != PreviewState::Idle && st != PreviewState::Error &&
      st != PreviewState::Released) {
    PreviewInput in;
    in.kind = PreviewInputKind::Evicted;
    in.range = range;
    Post(in, state_.positionUs, NowNs());
  }
}

void PreviewPlayer::AudioInterrupted(const std::string& reason) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  // A preview whose sound is gone (off, absent, failed) has nothing to lose.
  if (!state_.audioPlayable) return;
  const std::string why = reason.empty() ? "focusLoss" : reason;
  Emit("audioInterrupted", "{\"reason\":\"" + JsonEscape(why) + "\"}");
  if (state_.state == PreviewState::Playing ||
      state_.state == PreviewState::Buffering ||
      state_.state == PreviewState::Seeking) {
    PreviewInput in;
    in.kind = PreviewInputKind::Pause;
    Post(in, state_.positionUs, NowNs());
  }
  audioInterruption_ = why;
}

void PreviewPlayer::AppLifecycle(bool background, bool suspends) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  PreviewInput in;
  in.kind = background ? PreviewInputKind::AppBackground : PreviewInputKind::AppForeground;
  in.suspends = suspends;
  if (!background && clock_ && clockRate_ > 0) in.clockStalled = clock_->Stalled();
  const PreviewState before = state_.state;
  const bool held = state_.resumeOnForeground;
  const uint64_t gen = state_.gen;
  Post(in, state_.positionUs, NowNs());
  VIDEO_LOGI("video.preview.lifecycle id=%s %s suspends=%d stalled=%d held=%d %s -> %s seek=%d",
             id_.c_str(), background ? "background" : "foreground", suspends ? 1 : 0,
             in.clockStalled ? 1 : 0, (held || state_.resumeOnForeground) ? 1 : 0,
             PreviewStateName(before), PreviewStateName(state_.state),
             state_.gen != gen ? 1 : 0);
}

void PreviewPlayer::HandleOutputReset() {
  if (!outputResetPending_.exchange(false)) return;
  if (!state_.audioPlayable || audio_ == nullptr) return;
  // One restart per second at most: the restart opens the output again, and an
  // output that kept reporting resets must not keep the preview seeking.
  const int64_t now = NowNs();
  if (lastOutputResetNs_ > 0 && now - lastOutputResetNs_ < 1'000'000'000LL) return;
  lastOutputResetNs_ = now;
  VIDEO_LOGI("video.preview id=%s sound output reset in state %s", id_.c_str(),
             PreviewStateName(state_.state));
  PreviewInput in;
  in.kind = PreviewInputKind::AudioOutputReset;
  Post(in, state_.positionUs, now);
}

void PreviewPlayer::SetVolume(float v) {
  volume_ = v < 0 ? 0 : (v > 1 ? 1 : v);
  if (audio_) audio_->SetVolume(muted_ ? 0.f : volume_);
  NotifyAudible();
}

void PreviewPlayer::SetMuted(bool muted) {
  muted_ = muted;
  if (audio_) audio_->SetVolume(muted_ ? 0.f : volume_);
  NotifyAudible();
}

bool PreviewPlayer::AudiblePlayback() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return audio_ != nullptr && !muted_ && volume_ > 0.f;
}

void PreviewPlayer::SetAudibleListener(std::function<void(bool)> fn) {
  {
    std::lock_guard<std::mutex> l(audibleMu_);
    audibleListener_ = std::move(fn);
    audibleSent_ = -1;
  }
  NotifyAudible();
}

void PreviewPlayer::NotifyAudible() {
  const bool audible = AudiblePlayback();
  std::function<void(bool)> fn;
  {
    std::lock_guard<std::mutex> l(audibleMu_);
    if (!audibleListener_ || audibleSent_ == (audible ? 1 : 0)) return;
    audibleSent_ = audible ? 1 : 0;
    fn = audibleListener_;
  }
  fn(audible);
}

void PreviewPlayer::SetLoop(bool loop) {
  desiredLoop_.store(loop);
  std::lock_guard<std::recursive_mutex> lock(mu_);
  state_.loop = loop;
  opts_.controller.loop = loop;
  if (loop && state_.state == PreviewState::Ended) {
    PreviewInput in;
    in.kind = PreviewInputKind::Play;
    Post(in, state_.positionUs, NowNs());
  }
}

std::string PreviewPlayer::SnapshotJson() const {
  // The renderer can be replaced on another thread (view attach / detach).
  std::lock_guard<std::recursive_mutex> lock(mu_);
  VideoBufferInfo info;
  if (entry_) info = entry_->Info();
  // The buffer's own state: it can have finished since the last live check.
  const bool liveRec =
      state_.isLive && entry_ && info.state == VideoBufferState::Recording;
  std::ostringstream o;
  o << "{\"playerId\":\"" << id_ << "\",\"bufferId\":\""
    << (entry_ ? entry_->id() : "") << "\",\"bufferKind\":\""
    << (info.kind == VideoKind::Live ? "liveVideoBuffer" : "offlineVideoBuffer")
    << "\",\"state\":\"" << PreviewStateName(state_.state)
    << "\",\"positionUs\":" << state_.positionUs << ",\"durationUs\":";
  if (liveRec) {
    o << "null";
  } else if (timing_) {
    o << timing_->durationUs();
  } else {
    o << info.seekableRange.endUs;
  }
  o << ",\"seekableRange\":{\"startUs\":" << state_.seekableStartUs
    << ",\"endUs\":" << state_.seekableEndUs << "},\"liveEdgeUs\":";
  if (state_.isLive) {
    o << state_.liveEdgeUs;
  } else {
    o << "null";
  }
  o << ",\"atLiveEdge\":" << (state_.atLiveEdge ? "true" : "false")
    << ",\"playbackRate\":1,\"videoAttached\":"
    << (state_.videoAttached ? "true" : "false") << ",\"audio\":"
    << AudioStatusJson(*this, info) << ",\"stats\":{\"framesRendered\":";
  VideoRenderStats st;
  if (video_) st = video_->stats();
  o << st.rendered << ",\"framesDropped\":" << st.dropped
    << ",\"audioUnderruns\":" << underruns_.load()
    << ",\"mixAttached\":" << (audioProvider_ ? "true" : "false")
    << ",\"avOffsetMs\":" << st.avOffsetMsMean << ",\"renderer\":" << RendererJson()
    << ",\"sync\":" << SyncJson() << "}";
  int vw = 0;
  int vh = 0;
  if (VideoSize(&vw, &vh)) {
    o << ",\"videoSize\":{\"width\":" << vw << ",\"height\":" << vh << "}";
  }
  if (timing_) {
    o << ",\"composition\":{\"durationUs\":" << timing_->durationUs()
      << ",\"frames\":" << timing_->frameCount() << ",\"fps\":" << timing_->fps()
      << ",\"pieces\":" << timing_->plan().pieces.size() << ",\"overlays\":"
      << (composition_ ? composition_->overlays.size() : 0) << ",\"audio\":\""
      << (composition_ && composition_->audio == CompositionAudio::None
              ? "none"
              : (audioProvider_ && !trackMixer_ ? "mix" : "track"))
      << "\"}";
  }
  o << "}";
  return o.str();
}

bool PreviewPlayer::VideoSize(int* width, int* height) const {
  if (!entry_ || !entry_->packets()) return false;
  const VideoTrackInfo& t = entry_->packets()->track();
  if (t.codedWidth <= 0 || t.codedHeight <= 0) return false;
  compose::FramingSpec spec;
  if (!compose::ParseFraming(opts_.framing, 1, &spec).ok ||
      !compose::ValidateCanvas(spec.canvas).ok) {
    spec = compose::FramingSpec{};
  }
  compose::CanvasOutputSize(spec.canvas, t.displayWidth, t.displayHeight, t.codedWidth,
                            t.codedHeight, t.transform.rotationDegrees, 0, width, height);
  return true;
}

namespace {

std::string Num(double v) {
  if (!std::isfinite(v)) return "null";
  char b[48];
  std::snprintf(b, sizeof(b), "%.3f", v);
  return b;
}

std::string ErrorJson(const char* code, const std::string& message) {
  return std::string("{\"errorCode\":\"") + code + "\",\"message\":\"" + JsonEscape(message) +
         "\"}";
}

}  // namespace

void PreviewPlayer::RecordFrameShown() {
  framesSinceAttach_.fetch_add(1);
  const int64_t now = NowNs();
  std::lock_guard<std::mutex> l(shownMu_);
  shownNs_.push_back(now);
  while (!shownNs_.empty() && now - shownNs_.front() > 1'000'000'000LL) shownNs_.pop_front();
}

std::string PreviewPlayer::RendererJson() const {
  if (video_ == nullptr) return "null";
  double fps = 0;
  {
    const int64_t now = NowNs();
    std::lock_guard<std::mutex> l(shownMu_);
    for (int64_t t : shownNs_) fps += now - t <= 1'000'000'000LL ? 1 : 0;
  }
  std::ostringstream o;
  o << "{\"requested\":\"" << RendererModeName(opts_.renderer) << "\",\"fps\":" << fps;
  if (const auto* c = dynamic_cast<const CompositorRenderer*>(video_)) {
    const CompositorReadouts r = c->readouts();
    o << ",\"kind\":\"compositor\",\"framesPresented\":" << r.presented
      << ",\"framesDropped\":" << r.dropped << ",\"prerollSkipped\":" << r.prerollSkipped
      << ",\"gpuMsPerFrame\":" << Num(r.gpuMsPerFrame)
      << ",\"renderMsPerFrame\":" << Num(r.renderMsPerFrame)
      << ",\"bindMsPerFrame\":" << Num(r.bindMsPerFrame) << ",\"gpu\":\"" << JsonEscape(r.gpu)
      << "\",\"decoders\":[";
    if (!r.decoder.empty()) {
      o << "{\"provider\":\"" << JsonEscape(r.decoder) << "\",\"path\":\""
        << JsonEscape(r.decodePath) << "\",\"source\":0}";
    }
    // E24: the further sources' decoders, `k:provider/path/tier;…`.
    std::istringstream layers(r.sourceDecoders);
    std::string item;
    while (std::getline(layers, item, ';')) {
      const size_t colon = item.find(':');
      const size_t slash1 = item.find('/', colon == std::string::npos ? 0 : colon);
      const size_t slash2 = slash1 == std::string::npos ? std::string::npos : item.find('/', slash1 + 1);
      if (colon == std::string::npos || slash2 == std::string::npos) continue;
      o << ",{\"provider\":\"" << JsonEscape(item.substr(colon + 1, slash1 - colon - 1))
        << "\",\"path\":\"" << JsonEscape(item.substr(slash1 + 1, slash2 - slash1 - 1))
        << "\",\"tier\":\"" << JsonEscape(item.substr(slash2 + 1)) << "\",\"source\":"
        << item.substr(0, colon) << "}";
    }
    o << "],\"canvas\":{\"width\":" << r.canvasWidth << ",\"height\":" << r.canvasHeight
      << "},\"view\":{\"width\":" << r.viewWidth << ",\"height\":" << r.viewHeight
      << "},\"fellBack\":" << (r.fellBack ? "true" : "false");
    // E25: what this renderer was built to show (SDR, or HDR on an HDR display), and why.
    o << ",\"dynamicRange\":\"" << r.dynamicRange << "\",\"dynamicRangeReason\":\""
      << JsonEscape(r.dynamicRangeReason) << "\"";
    if (!r.openError.empty()) o << ",\"error\":\"" << JsonEscape(r.openError) << "\"";
    o << "}";
    return o.str();
  }
  const VideoRenderStats st = video_->stats();
  // The decoder the platform named (TakeVideoRenderer), else the display plan's.
  std::string provider = platformDecoder_.empty() ? displayDecision_.provider : platformDecoder_;
  std::string path = "display-layer";
#ifdef __ANDROID__
  provider = displayDecision_.provider;
  path = dynamic_cast<const FfmpegSurfaceRenderer*>(video_) != nullptr ? "ffmpeg-cpu" : "surface";
  const bool fellBack = displayDecision_.fellBack;
#else
  const bool fellBack = false;
#endif
  o << ",\"kind\":\"platform\",\"framesPresented\":" << st.rendered
    << ",\"framesDropped\":" << st.dropped
    << ",\"prerollSkipped\":0,\"gpuMsPerFrame\":null,\"renderMsPerFrame\":null,"
       "\"bindMsPerFrame\":null,\"gpu\":null,\"decoders\":[";
  if (!provider.empty()) {
    o << "{\"provider\":\"" << JsonEscape(provider) << "\",\"path\":\"" << path << "\"}";
  }
  o << "],\"canvas\":null,\"view\":null,\"fellBack\":" << (fellBack ? "true" : "false")
    << ",\"dynamicRange\":\"sdr\",\"dynamicRangeReason\":\"platform renderer\"}";
  return o.str();
}

PreviewRangeDecision PreviewPlayer::DynamicRange() const {
  compose::SourceColor clip;
  if (entry_ && entry_->packets()) {
    const VideoTrackInfo& t = entry_->packets()->track();
    clip = compose::SourceColorForTrack(t, t.range);
  }
  return ResolvePreviewDynamicRange(opts_.keepHdr, clip, CurrentPreviewHdrCaps());
}

bool PreviewPlayer::HdrOrLogClip() const {
  if (!entry_ || !entry_->packets()) return false;
  const VideoTrackInfo& t = entry_->packets()->track();
  return compose::IsHdrSource(compose::SourceColorForTrack(t, t.range));
}

bool PreviewPlayer::CompositorOnlyFeature() const {
  const bool mirrored = entry_ && entry_->packets() &&
                        entry_->packets()->track().transform.mirrorHorizontal;
  return AutoKeepsCompositor(!opts_.framing.empty(), !opts_.textsJson.empty(), HdrOrLogClip(),
                             opts_.keepHdr, mirrored && !kPlatformRendererMirrors);
}

RendererMode PreviewPlayer::ResolvedRenderer() const {
  if (composition_) {
    // A composition needs the compositor (the platform renderers cannot composite).
    return ResolveRendererMode(opts_.renderer, compose::HasGpuExportPlatform(), true, true);
  }
  if (forcePlatform_) return RendererMode::Platform;
  return ResolveRendererMode(opts_.renderer, compose::HasGpuExportPlatform(),
                             CompositorOnlyFeature());
}

PreviewPlayer::CompositorBase PreviewPlayer::compositorBase() const {
  CompositorBase b;
  b.ownerKey = id_;
  b.timeline = entry_ ? entry_->timeline() : nullptr;
  b.vsync = vsync_;
  b.framing = opts_.framing;
  b.textsJson = opts_.textsJson;
  {
    const PreviewRangeDecision range = DynamicRange();
    b.outputRequest = range.request;
    b.surfaceTransfer = range.transfer;
    b.dynamicRangeReason = range.reason;
  }
  if (composition_) {
    b.composition = [this] { return composition(); };
    b.entry = entry_;
  }
  b.policy = DisplayPolicy();
  return b;
}

sherpa_onnx::codec::Policy PreviewPlayer::DisplayPolicy() const {
  return sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
      sherpa_onnx::codec::Use::Display, opts_.decodePolicy,
      entry_ ? entry_->decodePolicy() : std::nullopt);
}

Status PreviewPlayer::AttachCompositor(CompositorFactory compositor, PlatformFactory platform) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  compositorFactory_ = std::move(compositor);
  platformFactory_ = std::move(platform);
  rendererFailPending_.store(false);
  // The previous renderer gives the view back before the compositor opens on it.
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  if (!entry_ || !entry_->packets() || !compositorFactory_) {
    return Status::Fail(kErrPreviewRenderFailed, "compositor preview without a clip");
  }
  auto r = compositorFactory_(compositorSwitched_);
  Status st = r ? r->Configure(entry_->packets()->track())
                : Status::Fail(kErrPreviewRenderFailed, "no compositor");
  if (!st.ok) {
    if (r) r->Close();
    VIDEO_LOGW("video.preview compositor did not start: %s", st.errorMessage.c_str());
    if (opts_.renderer == RendererMode::Auto && platformFactory_) {
      forcePlatform_ = true;
      return platformFactory_();
    }
    ReportVideoUnavailable(st);
    return st;
  }
  ownedVideo_ = std::move(r);
  video_ = ownedVideo_.get();
  usingCompositor_ = true;
  VIDEO_LOGI("video.preview renderer=compositor requested=%s", RendererModeName(opts_.renderer));
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

void PreviewPlayer::HandleCompositorFailure() {
  const Status fail = rendererFail_;
  const bool decoderProblem = fail.errorCode == kErrCodecUnsupported ||
                              fail.errorCode == kErrDecodeFailed ||
                              fail.errorCode == kErrDecoderUnavailable ||
                              fail.errorCode == kErrSwDecoderDisabled;
  VIDEO_LOGW("video.preview compositor failed (%s: %s)", fail.errorCode.c_str(),
             fail.errorMessage.c_str());
  if (decoderProblem && DisplayPolicy() == sherpa_onnx::codec::Policy::Hardware) {
    // `hardware` never shows the picture with a software decoder: no switch.
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    usingCompositor_ = false;
    ReportVideoUnavailable(Status::Fail(
        kErrDecoderUnavailable,
        "the hardware decoder cannot show this stream (" + fail.errorMessage + ")"));
    return;
  }
  if (decoderProblem && compositorFactory_ && !compositorSwitched_ && entry_ &&
      entry_->packets()) {
    // One switch per preview, to a software decoder from the current position.
    compositorSwitched_ = true;
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    auto r = compositorFactory_(true);
    if (r && r->Configure(entry_->packets()->track()).ok) {
      ownedVideo_ = std::move(r);
      video_ = ownedVideo_.get();
      VIDEO_LOGW("video.preview compositor: switching to a software decoder");
      PreviewInput in;
      in.kind = PreviewInputKind::SurfaceAttached;
      Post(in, state_.positionUs, NowNs());
      return;
    }
  }
  if (!decoderProblem && opts_.renderer == RendererMode::Auto && platformFactory_ && !forcePlatform_ &&
      composition_ == nullptr) {
    // The GPU path cannot run on this device: the platform renderer, once.
    forcePlatform_ = true;
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    usingCompositor_ = false;
    VIDEO_LOGW("video.preview compositor: handing the view to the platform renderer");
    const Status platform = platformFactory_();
    if (platform.ok) return;
    if (platform.errorCode == kErrPreviewDecoderBusy) {
      // The platform renderer waits for a display decoder (it attaches by itself
      // when one is released; play() rejects with the code until then). The
      // compositor's attach is gone: the view shows nothing meanwhile.
      PreviewInput gone;
      gone.kind = PreviewInputKind::SurfaceDetached;
      Post(gone, state_.positionUs, NowNs());
      SettleSeekWithoutView();
      return;
    }
    // No decoder for the policy: the platform renderer reported it already.
    if (!videoUnavailable_.ok) return;
  }
  PreviewInput in;
  in.kind = PreviewInputKind::RendererFailed;
  Post(in, state_.positionUs, NowNs());
}

std::string PreviewPlayer::CaptureFrameJson(const std::string& compareTo) {
  // The compositor stays alive while it is waited for; the pump goes on (X-2).
  std::shared_ptr<IVideoRenderer> held;
  {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (dynamic_cast<CompositorRenderer*>(video_) == nullptr) {
      return ErrorJson(kErrPreviewInvalidState,
                       video_ == nullptr ? "the preview has no view"
                                         : "captureFrame needs the compositor renderer: create the player with "
                                         "renderer: 'compositor'");
    }
    if (ownedVideo_.get() != video_) {
      return ErrorJson(kErrPreviewInvalidState, "the preview's compositor is not its own");
    }
    held = ownedVideo_;
  }
  auto* c = static_cast<CompositorRenderer*>(held.get());
  CompositorRenderer::Capture cap;
  Status st = c->CaptureLast(&cap, 3'000'000);
  if (!st.ok) return ErrorJson(kErrPreviewInvalidState, st.errorMessage);
  const size_t n = static_cast<size_t>(cap.width) * cap.height;
  image::RgbFrame rgb;
  rgb.width = cap.width;
  rgb.height = cap.height;
  rgb.sourceVideoBufferId = entry_ ? entry_->id() : "";
  rgb.sourcePtsUs = cap.ptsUs;
  rgb.sourceFrameIndex = cap.frameIndex;
  rgb.rgb.resize(n * 3);
  for (size_t i = 0; i < n; ++i) {
    rgb.rgb[i * 3] = cap.rgba[i * 4];
    rgb.rgb[i * 3 + 1] = cap.rgba[i * 4 + 1];
    rgb.rgb[i * 3 + 2] = cap.rgba[i * 4 + 2];
  }
  std::ostringstream o;
  if (!compareTo.empty()) {
    int w = 0, h = 0;
    auto pin = image::ImageRegistry::Instance().PinFrame(compareTo, 0);
    if (!pin || pin.width() != cap.width || pin.height() != cap.height) {
      return ErrorJson(kErrPreviewInvalidArgument,
                       "compareTo must be an image of " + std::to_string(cap.width) + "x" +
                           std::to_string(cap.height) +
                           (pin ? " (it is " + std::to_string(pin.width()) + "x" +
                                      std::to_string(pin.height()) + ")"
                                : " (not found)"));
    }
    (void)w;
    (void)h;
    double se = 0, sa = 0;
    int maxErr = 0;
    for (size_t i = 0; i < n * 3; ++i) {
      const int d = std::abs(static_cast<int>(rgb.rgb[i]) - static_cast<int>(pin.data()[i]));
      maxErr = std::max(maxErr, d);
      se += static_cast<double>(d) * d;
      sa += d;
    }
    const double mse = se / static_cast<double>(n * 3);
    const double psnr = mse <= 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
    o << ",\"psnrDb\":" << Num(psnr) << ",\"maxError\":" << maxErr
      << ",\"meanError\":" << Num(sa / static_cast<double>(n * 3));
  }
  const std::string img = image::ImageRegistry::Instance().CreateEmpty();
  if (!image::ImageRegistry::Instance().AppendRgbFrame(img, std::move(rgb),
                                                       image::ImageThresholdPathType::HeapOrigin)) {
    image::ImageRegistry::Instance().Release(img);
    return ErrorJson(kErrPreviewInvalidState, "could not store the captured frame");
  }
  std::ostringstream j;
  j << "{\"imageBufferId\":\"" << img << "\",\"width\":" << cap.width
    << ",\"height\":" << cap.height << ",\"sourcePtsUs\":" << cap.ptsUs
    << ",\"sourceFrameIndex\":" << cap.frameIndex << ",\"outputPtsUs\":" << cap.outPtsUs
    << o.str() << "}";
  return j.str();
}

void PreviewPlayer::StartFeeds(const PreviewEffect& e) {
  gen_.store(e.gen);
  sync_.holdoffNs = NowNs() + 1'500'000'000LL;
  if (video_ && entry_) {
    if (video_->IsSequenceRenderer()) {
      // E5: the compositor decodes the composition's output frames itself.
      vfeed_.reset();
      (void)video_->StartSequence(e.tUs, e.gen, false);
    } else {
      vfeed_ = std::make_unique<VideoFeeder>(entry_, video_);
      vfeed_->Start(e.tUs, e.mode, e.gen);
      video_->SetPrerollUntil(e.mode == ::sherpa_onnx::video::SeekMode::Accurate
                                  ? vfeed_->targetUs()
                                  : e.tUs);
    }
    video_->onFirstFrameShown = [this](uint64_t g, int64_t pts) {
      PreviewInput in;
      in.kind = PreviewInputKind::FirstFrameShown;
      in.gen = g;
      in.shownPtsUs = pts;
      Post(in, pts, NowNs());
      std::ostringstream j;
      j << "{\"positionUs\":" << pts << "}";
      Emit("firstFrameRendered", j.str());
      int vw = 0;
      int vh = 0;
      // Only a size that changed since the last event (a seek shows a first frame too).
      if (VideoSize(&vw, &vh) &&
          videoSizeSent_.exchange((static_cast<int64_t>(vw) << 32) | vh) !=
              ((static_cast<int64_t>(vw) << 32) | vh)) {
        std::ostringstream sz;
        sz << "{\"width\":" << vw << ",\"height\":" << vh << "}";
        Emit("videoSizeChanged", sz.str());
      }
    };
    video_->onEos = [this](uint64_t g) {
      const uint64_t current = gen_.load();
      if (g != 0 && g != current) {
        return;
      }
      PreviewInput in;
      in.kind = PreviewInputKind::VideoEos;
      Post(in, state_.positionUs, NowNs());
    };
    video_->onFrameShown = [this](uint64_t, int64_t) { RecordFrameShown(); };
    video_->onDecoderLost = [this](uint64_t g) {
      // X-4: the decoder was opened again (its session was lost in the
      // background); the picture restarts at the position, as a seek.
      if (g != gen_.load()) return;
      PreviewInput in;
      in.kind = PreviewInputKind::Seek;
      in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
      in.tUs = state_.positionUs;
      (void)Post(in, state_.positionUs, NowNs());
    };
    video_->onFramePresented = [this](uint64_t g, int64_t pts, int64_t at) {
      if (g == gen_.load()) RecordPresented(pts, at);
    };
    video_->onFailed = [this](Status st) {
      bool switchable = usingCompositor_;
#ifdef __ANDROID__
      switchable = switchable || window_ != nullptr;
#endif
      if (switchable) {
        // Runs on the pump thread: PumpOnce decides between a decoder switch
        // (or the compositor's hand-over) and the generic renderer failure.
        rendererFail_ = std::move(st);
        rendererFailPending_.store(true);
        return;
      }
      PreviewInput in;
      in.kind = PreviewInputKind::RendererFailed;
      Post(in, state_.positionUs, NowNs());
    };
  }
  if (e.loopRestart && wrapActive_ && audio_ && afeed_) {
    // The sound ran on through the end of the clip: only the picture restarts, and the
    // clock's next segment starts where the output's next run does.
    afeed_->SetGeneration(e.gen);
    afeed_->WrapConsumed();
    wrapMap_ = true;
    wrapMapFrame_ = wrapFrame_;
    wrapActive_ = false;
  } else if (audio_ && entry_ && state_.audioPlayable &&
      (entry_->audioTrack() != nullptr || audioProvider_ != nullptr)) {
    wrapActive_ = false;
    afeed_ = std::make_unique<AudioFeeder>(entry_, audio_, audioProvider_);
    afeed_->wantsLoop = [this] { return desiredLoop_.load() && !live_; };
    afeed_->acceptsWrap = [this](int64_t frame) {
      const int rate = std::max(AudioRate(), 1);
      const int64_t endUs =
          audioClock_.anchorPtsUs + ((frame - audioClock_.anchorFrame) * 1000000LL) / rate;
      return std::llabs(endUs - state_.seekableEndUs) <= 150'000;
    };
    afeed_->onWrap = [this](uint64_t g, int64_t frame) {
      wrapFrame_ = frame;
      wrapActive_ = true;
      // The sound is fed to its end as far as the controller is concerned.
      PreviewInput in;
      in.kind = PreviewInputKind::AudioEos;
      in.gen = g;
      Post(in, state_.positionUs, NowNs());
    };
    // A composition's sound ends with its picture; a provider needs no clip track.
    if (timing_) afeed_->SetDurationUs(timing_->durationUs());
    // A failure from here on (the output's open or a write, both on this
    // stack) is handled by the next pump: it closes the output.
    audio_->onFailed = [this](Status st) {
      audioFail_ = std::move(st);
      audioFailPending_.store(true);
    };
    const AudioTrackInfo none;
    const Status configured =
        afeed_->Configure(entry_->audioTrack() != nullptr ? *entry_->audioTrack() : none);
    if (!configured.ok && !audioFailPending_.load()) {
      // The decoder could not open the track: decodeFailed (or
      // unsupportedCodec), as the output's own failure is outputFailed.
      audioFail_ = configured.errorCode == kErrAudioCodecUnsupported ||
                           configured.errorCode == kErrPreviewAudioOutputFailed
                       ? configured
                       : Status::Fail(kErrAudioDecodeFailed, configured.errorMessage);
      audioFailPending_.store(true);
    }
    if (!configured.ok) {
      // Nothing to feed: its decoder or its output did not open (a feeder
      // started like that read into an unconfigured ring and crashed). The
      // next pump handles the failure.
      afeed_.reset();
      EnsurePump();
      return;
    }
    if (AudioRate() > 0) {
      audioClock_.sampleRate = AudioRate();
    }
    afeed_->Start(e.tUs, e.gen);
    afeed_->onEos = [this](uint64_t g) {
      PreviewInput in;
      in.kind = PreviewInputKind::AudioEos;
      in.gen = g;
      Post(in, state_.positionUs, NowNs());
    };
    audio_->SetVolume(muted_ ? 0.f : volume_);
  }
  if (video_ || audio_) EnsurePump();
}

void PreviewPlayer::ExecuteEffects(const std::vector<PreviewEffect>& fx) {
  PreviewInput pendingShown;
  bool haveShown = false;
  for (const auto& e : fx) {
    switch (e.kind) {
      case PreviewEffectKind::RequestDecoder: {
        auto slot = DecoderPool::Instance().AcquireSlot(DecoderClass::Display,
                                                        id_, 0);
        if (slot.ok()) {
          displaySlot_ = std::move(slot.value);
        } else {
          VIDEO_LOGW("video.preview decoder busy %s",
                     slot.status.errorMessage.c_str());
        }
        break;
      }
      case PreviewEffectKind::ReleaseDecoder:
        displaySlot_.Reset();
        break;
      case PreviewEffectKind::ClockSetRate:
        clockRate_ = e.rate;
        if (clock_) clock_->SetRate(e.rate, e.tUs);
        if (e.rate > 0 && audio_ && !state_.audioEos) {
          int64_t head = audio_->HeadPosition();
          int64_t fp = 0;
          int64_t nt = 0;
          if (OutputTimestamp(&fp, &nt)) {
            head = fp;
          }
          if (AudioRate() > 0) {
            audioClock_.sampleRate = AudioRate();
          }
          if (wrapMap_) {
            audioClock_.ResetSegment(0, wrapMapFrame_, NowNs());
            wrapMap_ = false;
          } else {
            audioClock_.ResetSegment(e.tUs, head, NowNs());
          }
          audioClock_.framesWritten = audio_->FramesWritten();
          audioClock_.rate = e.rate;
        }
        break;
      case PreviewEffectKind::AudioStart:
        // An output whose stream ended has nothing left to play: a start would run
        // it empty (an underrun) until the loop seek or the end.
        // (unless it still holds sound the end of the clip waits for)
        if (audio_ && (!audioDrain_.ended() || !audio_->PlayedOut())) {
          audio_->Start();
        }
        break;
      case PreviewEffectKind::AudioPause:
        if (audio_) audio_->Pause();
        break;
      case PreviewEffectKind::FlushAll: {
        gen_.store(e.gen);
        const bool keepSound = e.loopRestart && wrapActive_ && audio_ && afeed_;
        if (video_) video_->Flush(e.gen);
        if (!keepSound) {
          if (audio_) audio_->Flush(e.gen);
          audioFlushNs_ = NowNs();
          wrapActive_ = false;
        }
        audioDrain_.Reset();
        drainWaitSinceNs_ = 0;
        starved_ = false;
        starvedWritten_ = 0;
        drySinceNs_ = 0;
        if (vfeed_) vfeed_->Flush(e.gen);
        if (afeed_ && !keepSound) afeed_->Flush(e.gen);
        break;
      }
      case PreviewEffectKind::StartFeed:
        // The seek command being posted owns this seek; one the player starts
        // itself carries the running command over.
        if (incomingSeek_) {
          pendingSeek_ = std::move(incomingSeek_);
          incomingSeek_ = nullptr;
        }
        StartFeeds(e);
        // Without a view nothing shows the seek's first frame: it is shown
        // at once. (A play of the sound alone starts the feeds while playing.)
        if (!video_ && state_.state == PreviewState::Seeking) {
          pendingShown.kind = PreviewInputKind::FirstFrameShown;
          pendingShown.gen = e.gen;
          pendingShown.shownPtsUs = e.tUs;
          haveShown = true;
        }
        break;
      case PreviewEffectKind::EmitSuperseded:
      case PreviewEffectKind::ResolveSeek: {
        if (!pendingSeek_) break;
        PreviewSeekOutcome o;
        o.result = e.kind == PreviewEffectKind::EmitSuperseded
                       ? "superseded"
                       : (e.code == "clamped" ? "clamped" : "completed");
        o.requestedUs = e.tUs;
        o.actualUs = e.actualUs;
        SeekDone done = std::move(pendingSeek_);
        pendingSeek_ = nullptr;
        done(o);
        break;
      }
      case PreviewEffectKind::EmitSeekCompleted: {
        const char* mode = "exact";
        if (e.mode == ::sherpa_onnx::video::SeekMode::Keyframe) {
          mode = "keyframe";
        }
        if (e.mode == ::sherpa_onnx::video::SeekMode::ClosestKeyframe) {
          mode = "closestKeyframe";
        }
        std::ostringstream j;
        j << "{\"result\":{\"status\":\""
          << (e.code.empty() ? "completed" : e.code) << "\",\"requestedUs\":"
          << e.tUs << ",\"actualUs\":" << e.actualUs
          << "},\"mode\":\"" << mode << "\"}";
        Emit("seekCompleted", j.str());
        EmitProgress(true);
        break;
      }
      case PreviewEffectKind::EmitEnded:
        Emit("ended", "{}");
        break;
      case PreviewEffectKind::EmitError: {
        const std::string code =
            e.code.empty() ? std::string(kErrPreviewRenderFailed) : e.code;
        std::ostringstream j;
        j << "{\"code\":\"" << JsonEscape(code) << "\",\"message\":\""
          << JsonEscape(e.message) << "\"}";
        Emit("error", j.str());
        // A seek command that was running will not end any more.
        FailSeeks(Status::Fail(code.c_str(), e.message.empty() ? code : e.message));
        break;
      }
      case PreviewEffectKind::EmitAudioUnavailable: {
        const std::string code =
            e.code.empty() ? std::string(kErrPreviewAudioOutputFailed) : e.code;
        std::string codec = "null";
        if (entry_ && entry_->audioTrack()) {
          const AudioTrackInfo* a = entry_->audioTrack();
          codec = "\"" +
                  JsonEscape(a->codecName.empty() ? AudioCodecName(a->codec)
                                                  : a->codecName) +
                  "\"";
        }
        std::ostringstream j;
        j << "{\"reason\":\"" << AudioUnavailableReason(code) << "\",\"code\":\""
          << JsonEscape(code) << "\",\"message\":\""
          << JsonEscape(e.message.empty() ? code : e.message)
          << "\",\"codec\":" << codec << ",\"atUs\":" << e.tUs
          << ",\"videoContinues\":true}";
        Emit("audioUnavailable", j.str());
        audioFailCode_ = code;
        break;
      }
      case PreviewEffectKind::EmitPositionEvicted: {
        // `tUs` is where the playhead was; the state already moved on.
        std::ostringstream j;
        j << "{\"previousUs\":" << e.tUs << ",\"newUs\":" << e.actualUs << "}";
        Emit("positionEvicted", j.str());
        VIDEO_LOGI("video.preview.live evicted id=%s fromUs=%lld toUs=%lld",
                   id_.c_str(), static_cast<long long>(e.tUs),
                   static_cast<long long>(e.actualUs));
        break;
      }
      case PreviewEffectKind::EmitSeekClamped: {
        std::ostringstream j;
        j << "{\"requestedUs\":" << e.tUs << ",\"actualUs\":" << e.actualUs
          << ",\"reason\":\"" << e.message << "\"}";
        Emit("seekClamped", j.str());
        break;
      }
      case PreviewEffectKind::EmitLiveEdgeResync: {
        std::ostringstream j;
        // The lag is a readout in ms (as live.maxLatencyMs it is compared with).
        j << "{\"lagMs\":" << Num(static_cast<double>(e.tUs) / 1000.0) << ",\"newUs\":"
          << e.actualUs << "}";
        Emit("liveEdgeResynced", j.str());
        break;
      }
      case PreviewEffectKind::SwitchMonotonicClock: {
        // The sound is gone: the clock goes on without it at the rate the play
        // state has (stopped while paused, seeking or buffering) from the
        // position (with sound, that is the output's position, not clock_'s).
        afeed_.reset();
        if (audio_) {
          if (outputCounts_) ownUnderrunsBase_ = underruns_.load();
          audio_->onFailed = nullptr;
          audio_->Close();
          audio_ = nullptr;
          NotifyAudible();
        }
        starved_ = false;
        const int64_t at = state_.positionUs;
        if (!clock_ || !clock_->ContinueWithoutAudio(clockRate_, at)) {
          auto mono = std::make_unique<MonotonicClock>(now_);
          mono->SetRate(clockRate_, at);
          clock_ = std::move(mono);
        }
        VIDEO_LOGW("video.preview id=%s sound gone (%s): clock at %lld us, rate %.0f",
                   id_.c_str(), audioFail_.errorCode.c_str(),
                   static_cast<long long>(at), clockRate_);
        break;
      }
      default:
        break;
    }
  }
  if (haveShown) {
    // Apply without nested Post while still in Post's lock: update via Handle.
    auto r = PlaybackController::Handle(state_, pendingShown, pendingShown.shownPtsUs,
                                        NowNs());
    if (r.status.ok) {
      state_ = r.state;
      // Without a renderer nothing else reports the first frame: its effects
      // (clock rate, audio start, seekCompleted) are the only way the seek ends.
      ExecuteEffects(r.effects);
    }
  }
}

void PreviewPlayer::PumpOnce() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (rendererFailPending_.exchange(false)) {
    if (usingCompositor_) {
      HandleCompositorFailure();
    } else {
#ifdef __ANDROID__
      HandleRendererFailure();
#endif
    }
  }
  if (pendingVideo_) AttachWaitingVideo();
  HandleAudioFailure();
  HandleOutputReset();
  int64_t clockUs = state_.positionUs;
  if (clock_) clockUs = clock_->NowMediaUs();
  // An audio-mastered clock (iOS synchronizer) already is the audio time. The
  // AudioTrack-style estimate needs head/timestamp reports that only the
  // Android renderer provides; on iOS it stayed at 0 while audio was queued.
  const bool clockIsAudio = clock_ && clock_->audioMastered();
  if (!clockIsAudio && audio_ && state_.audioPlayable && !state_.audioEos &&
      state_.state == PreviewState::Playing) {
    int64_t fp = 0, nt = 0;
    if (OutputTimestamp(&fp, &nt)) {
      audioClock_.OnTimestamp(fp, nt);
    } else {
      audioClock_.OnHead(audio_->HeadPosition());
    }
    audioClock_.framesWritten = audio_->FramesWritten();
    bool snapped = false;
    clockUs = audioClock_.ApplyGuards(audioClock_.Media(NowNs()), NowNs(),
                                      &snapped);
    state_.positionUs = clockUs;
  } else if (clock_) {
    state_.positionUs = clockUs;
  }
  RefreshLive(clockUs);
  CheckLiveData(clockUs);
  if (state_.state == PreviewState::Playing) {
    EmitProgress(false);
  }
  const int fed = vfeed_ ? vfeed_->Pump() : 0;
  // A renderer that refuses the packets of a seek will show no frame for it:
  // the seek ends where it was going (as without a view), so the command's
  // promise settles instead of waiting for good.
  if (vfeed_ && vfeed_->submitFailed() && state_.state == PreviewState::Seeking) {
    VIDEO_LOGW("video.preview.seek ends without a frame id=%s targetUs=%lld (renderer refused it)",
               id_.c_str(), static_cast<long long>(state_.pendingSeekUs));
    PreviewInput shown;
    shown.kind = PreviewInputKind::FirstFrameShown;
    shown.gen = state_.gen;
    shown.tUs = state_.pendingSeekUs;
    shown.shownPtsUs = state_.pendingSeekUs;
    Post(shown, state_.pendingSeekUs, NowNs());
  }
  // The whole stream was fed and the renderer shows no frame for the seek (its
  // decoder lost them all, or the one frame the seek lands on was the last): the
  // seek ends where it was going, as for a renderer that refuses the packets. A
  // decoder that holds its last frames back is told the end first and answers
  // within the bound.
  if (vfeed_ && vfeed_->eos() && state_.state == PreviewState::Seeking) {
    const int64_t now = NowNs();
    if (seekFeedEndedNs_ == 0) {
      seekFeedEndedNs_ = now;
    } else if (now - seekFeedEndedNs_ >= kSeekNoFrameAfterEosNs) {
      VIDEO_LOGW("video.preview.seek ends without a frame id=%s targetUs=%lld (no frame after the end of the stream)",
                 id_.c_str(), static_cast<long long>(state_.pendingSeekUs));
      seekFeedEndedNs_ = 0;
      PreviewInput shown;
      shown.kind = PreviewInputKind::FirstFrameShown;
      shown.gen = state_.gen;
      shown.tUs = state_.pendingSeekUs;
      shown.shownPtsUs = state_.pendingSeekUs;
      Post(shown, state_.pendingSeekUs, NowNs());
    }
  } else {
    seekFeedEndedNs_ = 0;
  }
  if (afeed_) afeed_->Pump();
  HandleAudioFailure();
  TrackUnderruns();
  {
    // A failure the renderer met while the feeder submitted (a decoder that lost its
    // session): handled here, off the feeder's stack, because it restarts the feed.
    Status lost;
    if (video_ && video_->TakeFailure(&lost)) {
      PreviewInput in;
      in.kind = PreviewInputKind::RendererFailed;
      in.status = lost;
      Post(in, state_.positionUs, NowNs());
    }
  }
  // The sound is over and all of it is in the output: tell the output now (it plays
  // what it holds and stops) rather than leave it started until it runs empty before
  // the picture ends (the platform counts that as an underrun, once per loop).
  if (audio_ && state_.audioEos && state_.state == PreviewState::Playing && !wrapActive_ &&
      audioDrain_.ShouldEnd(true, audio_->FramesWritten())) {
    audio_->EndOfStream();
  }
  // The end of the sound ends the clip when there is no picture or the picture ended
  // before it: the controller waits for the output to play what it still holds (the
  // feeder is done up to a few hundred ms ahead of the speaker) before it ends and
  // pauses the output. A stuck output (never reports it played out) does not hold the
  // end back for long.
  if (state_.audioEos && !state_.audioDrained &&
      state_.state == PreviewState::Playing) {
    const int64_t now = NowNs();
    if (drainWaitSinceNs_ == 0) drainWaitSinceNs_ = now;
    constexpr int64_t kMaxDrainWaitNs = 1'500'000'000LL;
    // A sound that wraps is played out when the output reaches the start of its next run.
    const bool reachedWrap = wrapActive_ && audio_ && audio_->HeadPosition() >= wrapFrame_;
    if (!audio_ || (wrapActive_ ? reachedWrap : audio_->PlayedOut()) ||
        now - drainWaitSinceNs_ > kMaxDrainWaitNs) {
      const bool timedOut = audio_ && !wrapActive_ && !audio_->PlayedOut();
      VIDEO_LOGI("video.preview.audio drained id=%s written=%lld waitedMs=%lld%s",
                 id_.c_str(),
                 static_cast<long long>(audio_ ? audio_->FramesWritten() : 0),
                 static_cast<long long>((now - drainWaitSinceNs_) / 1000000),
                 timedOut ? " timeout" : "");
      drainWaitSinceNs_ = 0;
      PreviewInput in;
      in.kind = PreviewInputKind::AudioDrained;
      in.gen = gen_.load();
      Post(in, clockUs, now);
    }
  }
  // A paused picture stays: the clock stands still, so the frame after it
  // would be one frame early and still be shown. Decoded frames wait in the
  // renderer until playback resumes or the next seek flushes them.
  const bool holdPicture = state_.state == PreviewState::Paused ||
                           state_.state == PreviewState::Ready;
  if (video_ && !holdPicture) {
#ifdef __ANDROID__
    const int64_t vs =
        static_cast<int64_t>(1e9 / (refreshHz_ > 1 ? refreshHz_ : 60.0));
#else
    const int64_t vs = 16'666'666;
#endif
    video_->Drain(clockUs, NowNs(), vs);
  }
  pumpIntervalUs_.store(NextPumpIntervalUs(fed), std::memory_order_relaxed);
}

int64_t PreviewPlayer::NextPumpIntervalUs(int fed) const {
  constexpr int64_t kBusyUs = 5'000;
  // A decoder that announces its free input slots wakes the pump to feed them:
  // a round that stopped short of the burst (the decoder took what it had
  // room for) needs no poll after it.
  const bool wakesOnInput = video_ != nullptr && video_->WakesPumpOnInput() &&
                            fed < VideoFeeder::kBurst;
  // Anything in motion keeps the 5 ms pace: a seek, the start, a live
  // buffer, sound (its output is fed from here), a feed that is filling up.
  if ((fed > 0 && !wakesOnInput) || fed >= VideoFeeder::kBurst || state_.isLive ||
      pendingVideo_ || (audio_ && state_.audioPlayable)) {
    return kBusyUs;
  }
  switch (state_.state) {
    case PreviewState::Playing: {
      if (video_ != nullptr) {
        const int64_t own = video_->PlayingPumpIntervalUs();
        if (own > 0) return own;
      }
      // Video alone: the renderer holds what it was fed (a display layer
      // queue, the compositor's decoded frames) and every frame is released
      // up to two vsyncs ahead of its time, so half a frame is soon enough.
      int64_t frameUs = 33'333;
      if (entry_ && entry_->packets()) {
        const auto& fps = entry_->packets()->track().nominalFps;
        if (fps.num > 0 && fps.den > 0) frameUs = 1'000'000LL * fps.den / fps.num;
      }
      return std::clamp<int64_t>(frameUs / 2, kBusyUs, 16'000);
    }
    case PreviewState::Paused:
    case PreviewState::Ready:
    case PreviewState::Ended:
    case PreviewState::Error:
      // Nothing moves until a command, which wakes the pump.
      return 20'000;
    default:
      return kBusyUs;
  }
}

void PreviewPlayer::WakePump() {
  {
    std::lock_guard<std::mutex> lock(pumpWakeMu_);
    pumpWake_ = true;
  }
  pumpWakeCv_.notify_one();
}

int PreviewPlayer::AudioRate() const {
  if (audioProvider_) return audioProvider_->sampleRate();
  if (entry_ && entry_->audioTrack()) return entry_->audioTrack()->sampleRate;
  return 0;
}

Status PreviewPlayer::SetAudioProvider(std::shared_ptr<IPcmProvider> provider) {
  std::lock_guard<std::mutex> serial(compositionMu_);
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (provider && (audio_ == nullptr || !state_.audioPlayable)) {
    return Status::Fail(kErrPreviewAudioUnsupported,
                        "this preview has no audio output (the clip has no playable "
                        "audio track)");
  }
  // The old feeder stops now (it may hold the previous provider): whatever
  // the seek below does, nothing renders the old sound after this returns.
  afeed_.reset();
  if (audio_) audio_->Flush(gen_.load());
  audioProvider_ = std::move(provider);
  if (composition_) {
    // A mixer replaces the clip's cut track; none gives the track back.
    trackMixer_.reset();
    if (!audioProvider_) {
      Status st = ApplyCompositionAudioLocked();
      if (!st.ok) return st;
    }
  }
  // Restart the feeds where the preview is, with the new sound.
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
  in.tUs = state_.positionUs;
  // A preview that has not started yet takes the provider at its first start.
  (void)Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

// --- E5: the composition ---------------------------------------------------------

std::shared_ptr<const PreviewCompositionSpec> PreviewPlayer::composition() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return composition_;
}

int64_t PreviewPlayer::compositionDurationUs() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return timing_ ? timing_->durationUs() : 0;
}

bool PreviewPlayer::CompositionAudioFormat(int* sampleRate, int* channels) const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!composition_ || !state_.audioPlayable) return false;
  if (audioProvider_) {
    *sampleRate = audioProvider_->sampleRate();
    *channels = std::min(audioProvider_->channels(), 2);
    return true;
  }
  if (composition_->audio == CompositionAudio::Mix) {
    // The mixer is attached later: its format is not known yet; stereo 48 kHz is
    // what a mix plan defaults to, and the output follows the provider on open.
    *sampleRate = 48000;
    *channels = 2;
    return true;
  }
  return false;
}

struct PreviewPlayer::CompositionAudioPlan {
  CompositionAudio audio = CompositionAudio::Track;
  /** Some source of the composition has a playable sound. */
  bool trackOk = false;
  /** The clip has no audio track (and no other source sounds). */
  bool absent = false;
  /** Track: the clip's track (and the other sources') cut like the picture. */
  mix::MixPlan plan;
  /** Track, no mixer playing yet: the new one (taken at the commit). */
  std::shared_ptr<mix::AudioMixer> created;
};

Status PreviewPlayer::PrepareCompositionAudio(const PreviewCompositionSpec& spec,
                                              const compose::Composition& timing, bool haveMixer,
                                              CompositionAudioPlan* out) const {
  const AudioTrackInfo* track = entry_->audioTrack();
  const bool clipOk = SourceHasAudio(entry_);
  // E24: other sources (segments of other files, video layers) sound too.
  bool trackOk = clipOk;
  int channels = clipOk ? std::clamp(track->channels, 1, 2) : 1;
  if (spec.loaded) {
    for (const auto& v : spec.loaded->videos) {
      if (v && v != entry_ && SourceHasAudio(v)) {
        trackOk = true;
        channels = std::max(channels, std::clamp(v->audioTrack()->channels, 1, 2));
      }
    }
  }
  out->audio = spec.audio;
  out->trackOk = trackOk;
  out->absent = track == nullptr && !trackOk;
  if (spec.audio != CompositionAudio::Track || !trackOk) return Status::Ok();
  // The clip's track cut like the picture: a mix with one clip per source piece
  // of the snapped plan (the export's `TrackMixPlan`), exact ranges.
  const int rate = clipOk && track->sampleRate > 0 ? track->sampleRate : 48000;
  out->plan = spec.loaded ? CompositionTrackMix(*spec.loaded, timing.plan(), rate, channels)
                          : mix::TrackMixPlan(timing.plan(), entry_->id(), rate, channels);
  if (haveMixer) return Status::Ok();  // a live swap of the plan, before the commit
  auto created = mix::AudioMixer::Create(out->plan, VideoRegistry::Instance().cacheDir(), nullptr);
  if (!created.ok()) return created.status;
  created.value->SetExactVideoRanges(true);
  // The exact-range flag is read when sources are acquired: rebuild with it set.
  Status st = created.value->Update(out->plan, nullptr);
  if (!st.ok) return st;
  out->created = created.value;
  return Status::Ok();
}

void PreviewPlayer::CommitCompositionAudioLocked(CompositionAudioPlan& p) {
  auto silence = [&] {
    trackMixer_.reset();
    audioProvider_.reset();
    afeed_.reset();
  };
  if (p.audio == CompositionAudio::None) {
    state_.audioDecision = AudioDecision::Off;
    state_.audioOff = true;
    state_.audioPlayable = false;
    state_.noAudio = true;
    silence();
    return;
  }
  state_.audioOff = false;
  if (p.audio == CompositionAudio::Mix) {
    // The sound is a mixer attached with `SetAudioProvider`.
    state_.audioDecision = AudioDecision::Track;
    state_.audioPlayable = true;
    state_.noAudio = false;
    if (trackMixer_) silence();
    return;
  }
  if (!p.trackOk) {
    state_.audioDecision = p.absent ? AudioDecision::Absent : AudioDecision::Unsupported;
    state_.audioPlayable = false;
    state_.noAudio = true;
    silence();
    return;
  }
  state_.audioDecision = AudioDecision::Track;
  state_.audioPlayable = true;
  state_.noAudio = false;
  if (p.created) {
    trackMixer_ = p.created;
    audioProvider_ = mix::bridge::MakePreviewProvider(trackMixer_);
    afeed_.reset();
  }
}

Status PreviewPlayer::ApplyCompositionAudioLocked() {
  CompositionAudioPlan p;
  Status st = PrepareCompositionAudio(*composition_, *timing_, trackMixer_ != nullptr, &p);
  if (!st.ok) return st;
  if (trackMixer_ && p.audio == CompositionAudio::Track && p.trackOk) {
    // Live swap at a block boundary: the sound neither flushes nor restarts.
    st = trackMixer_->Update(p.plan, nullptr);
    if (!st.ok) return st;
  }
  CommitCompositionAudioLocked(p);
  return Status::Ok();
}

Status PreviewPlayer::SetComposition(std::shared_ptr<const PreviewCompositionSpec> spec) {
  // One update at a time. The player's lock only for the checks and the
  // commit: loading, image decodes, the timing and the sound's plan, and the
  // wait for the render thread run while the pump goes on feeding (X-2).
  std::lock_guard<std::mutex> serial(compositionMu_);
  if (!spec) return Status::Fail(kErrPreviewInvalidArgument, "composition is missing");
  std::shared_ptr<mix::AudioMixer> runningMixer;
  {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (!entry_ || state_.isLive || entry_->timeline() == nullptr) {
      return Status::Fail(kErrPreviewInvalidArgument,
                          "a composition needs an offline video buffer");
    }
    if (opts_.renderer == RendererMode::Platform) {
      return Status::Fail(kErrPreviewInvalidArgument,
                          "a composition needs the compositor: renderer 'platform' cannot composite "
                          "segments, blanks or overlays");
    }
    if (!compose::HasGpuExportPlatform()) {
      return Status::Fail(kErrGpuUnavailable,
                          "a composition needs the GPU compositor, which this device cannot start");
    }
    if (video_ != nullptr && !video_->IsSequenceRenderer()) {
      return Status::Fail(kErrPreviewInvalidState,
                          "the view runs the clip without a composition: create the player with a "
                            "composition (renderer 'compositor' or 'auto'), or update it before a "
                            "view is attached");
    }
    runningMixer = trackMixer_;
  }
  std::shared_ptr<LoadedComposition> loaded;
  if (!spec->compositionJson.empty() && !spec->loaded) {
    // E24: the sources stay alive with the composition (their entries).
    auto own = std::make_shared<PreviewCompositionSpec>(*spec);
    loaded = std::make_shared<LoadedComposition>();
    Status ls = LoadComposition(spec->compositionJson, entry_, entry_->id(), loaded.get());
    if (!ls.ok) {
      return Status::Fail(ls.errorCode == kErrInvalidArgument ? kErrPreviewInvalidArgument
                                                               : ls.errorCode.c_str(),
                          ls.errorMessage);
    }
    own->loaded = loaded;
    spec = std::move(own);
  }
  auto built = BuildPreviewTiming(*entry_, *spec);
  if (!built.ok()) {
    return Status::Fail(built.status.errorCode == kErrDecoderBudget ? kErrDecoderBudget
                                                                    : kErrPreviewInvalidArgument,
                        built.status.errorMessage);
  }
  if (loaded) {
    // E24: over the decoder budget the composition is refused here, not by the view.
    Status bst = LayerSources::Check(*loaded, built.value, id_);
    if (!bst.ok) return bst;
    // The images are decoded now, while their files are open (as the overlays).
    Status ist = DecodeLoadedImages(loaded.get(), built.value.width(), built.value.height());
    if (!ist.ok) return Status::Fail(kErrPreviewInvalidArgument, ist.errorMessage);
  }
  // The overlay images are decoded here, for the canvas: their files are open
  // only during this call (and the GPU may not be there yet).
  {
    auto own = std::make_shared<PreviewCompositionSpec>(*spec);
    own->overlayImages.clear();
    for (size_t i = 0; i < own->overlays.size(); ++i) {
      OverlayImage img;
      Status ist = LoadOverlayImage(own->overlays[i], i, built.value.width(),
                                    built.value.height(), &img);
      if (!ist.ok) return Status::Fail(kErrPreviewInvalidArgument, ist.errorMessage);
      own->overlayImages.push_back(std::move(img));
    }
    spec = std::move(own);
  }
  auto timing = std::make_shared<const compose::Composition>(std::move(built.value));
  CompositionAudioPlan audio;
  {
    Status ast = PrepareCompositionAudio(*spec, *timing, runningMixer != nullptr, &audio);
    if (!ast.ok) return ast;
  }

  // The view's compositor takes it first (X-1); the player only after it did.
  // A compositor made meanwhile (a software switch) was made from the previous
  // composition: it is updated too.
  std::shared_ptr<IVideoRenderer> updated;
  std::shared_ptr<const PreviewCompositionSpec> beforeSpec;
  bool changed = false;
  bool soundSwapped = false;
  // A compositor that took the new composition goes back to the old one (and
  // its feed restarts when that changed the frames).
  auto setBack = [&] {
    if (!updated || !beforeSpec) return;
    bool back = false;
    auto* c = static_cast<CompositorRenderer*>(updated.get());
    if (!c->UpdateComposition(beforeSpec, &back).ok || !back) return;
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (video_ != updated.get()) return;
    const uint64_t g = gen_.load();
    video_->Flush(g);
    (void)video_->StartSequence(state_.positionUs, g, state_.state == PreviewState::Playing);
  };
  for (int round = 0;; ++round) {
    std::shared_ptr<IVideoRenderer> current;
    {
      std::lock_guard<std::recursive_mutex> lock(mu_);
      if (video_ != nullptr && !video_->IsSequenceRenderer()) {
        return Status::Fail(kErrPreviewInvalidState,
                            "the view runs the clip without a composition: create the player with a "
                            "composition (renderer 'compositor' or 'auto'), or update it before a "
                            "view is attached");
      }
      if (ownedVideo_.get() == video_ && dynamic_cast<CompositorRenderer*>(video_) != nullptr) {
        current = ownedVideo_;
      }
      beforeSpec = composition_;
      if (soundSwapped && (current == updated || round > 3)) {
        // --- The commit ---
        const bool first = composition_ == nullptr;
        const bool hadProvider = audioProvider_ != nullptr;
        composition_ = spec;
        timing_ = timing;
        CommitCompositionAudioLocked(audio);
        state_.seekableStartUs = 0;
        state_.seekableEndUs = timing_->durationUs();
        state_.positionUs = std::clamp<int64_t>(state_.positionUs, 0, timing_->durationUs());
        if (current && current == updated && changed) {
          // Changed frames restart the video feed alone at the same output
          // time; the sound was swapped live.
          const uint64_t g = gen_.load();
          video_->Flush(g);
          (void)video_->StartSequence(state_.positionUs, g, state_.state == PreviewState::Playing);
        }
        // The output's stream was ended (the sound reached its end): a new plan is swapped into
        // the mixer, but the feeder is done and the output stopped, so the feeds restart at the
        // position (flush, then start) to play what the new plan has from there.
        // The sound is cut or padded to the picture: a new length applies to the running feed
        // at once, and a feed already written to the old, shorter end starts over too.
        bool longerAfterItsEnd = false;
        if (afeed_) {
          longerAfterItsEnd = afeed_->fedToEnd() && timing_->durationUs() > afeed_->durationUs();
          afeed_->SetDurationUs(timing_->durationUs());
        }
        const bool audioChanged = first || (audioProvider_ != nullptr) != hadProvider ||
                                  audioDrain_.ended() || longerAfterItsEnd;
        if (state_.state == PreviewState::Ready || state_.state == PreviewState::Paused ||
            state_.state == PreviewState::Preparing || audioChanged) {
          // Feeds start over at the (clamped) position: a view not yet attached, or a
          // new kind of sound.
          if (state_.state != PreviewState::Idle && state_.state != PreviewState::Preparing &&
              state_.state != PreviewState::Released) {
            PreviewInput in;
            in.kind = PreviewInputKind::Seek;
            in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
            in.tUs = state_.positionUs;
            (void)Post(in, state_.positionUs, NowNs());
          }
        }
        return Status::Ok();
      }
    }
    if (current != updated && current) {
      Status u = static_cast<CompositorRenderer*>(current.get())->UpdateComposition(spec, &changed);
      if (!u.ok) {
        // Refused: nothing was taken (a compositor updated before is set back).
        setBack();
        return u;
      }
    }
    updated = current;
    if (!soundSwapped) {
      if (runningMixer && audio.audio == CompositionAudio::Track && audio.trackOk) {
        // Live swap at a block boundary: the sound neither flushes nor restarts.
        Status st = runningMixer->Update(audio.plan, nullptr);
        if (!st.ok) {
          setBack();
          return st;
        }
      }
      soundSwapped = true;
    }
  }
}

void PreviewPlayer::RecordPresented(int64_t ptsUs, int64_t presentAtNs) {
  if (presentAtNs <= 0 || state_.state != PreviewState::Playing) return;
  // A start or a seek restarts the sound and the picture: the first moments are
  // not steady playback (they would read as drift).
  if (NowNs() < sync_.holdoffNs) return;
  // The sound has ended (a picture that runs on after it): nothing plays to be
  // in sync with. The output's timestamps stopped with it, and its last one,
  // extrapolated, would count whatever happened since (a pause there read as
  // an offset of the pause's length for every frame after it).
  if (state_.audioEos) return;
  bool ok = false;
  int64_t heard = audioClock_.DeviceMedia(presentAtNs, &ok);
  if (!ok && clock_ && clock_->audioMastered()) {
    // iOS: the synchronizer's media time is the audio.
    heard = clock_->NowMediaUs() + (presentAtNs - NowNs()) / 1000;
    ok = true;
  }
  if (!ok) return;
  const double offsetUs = static_cast<double>(heard - ptsUs);
  SyncStats& s = sync_;
  const int64_t now = NowNs();
  if (s.firstNs == 0) {
    s.firstNs = now;
    s.bucketStartNs = now;
  }
  s.window.push_back({now, offsetUs});
  while (!s.window.empty() && now - s.window.front().atNs > 1'000'000'000LL) s.window.pop_front();
  ++s.count;
  if (s.count % 30 == 0) {
    // For the host scripts: the display's own record (SurfaceFlinger's desired present time is
    // `presentAtNs`) against this, frame by frame.
    VIDEO_LOGI("video.preview.sync n=%lld pts=%lld at=%lld heard=%lld offsetUs=%.0f",
               static_cast<long long>(s.count), static_cast<long long>(ptsUs),
               static_cast<long long>(presentAtNs), static_cast<long long>(heard), offsetUs);
  }
  s.sumUs += offsetUs;
  s.maxAbsUs = std::max(s.maxAbsUs, std::abs(offsetUs));
  s.bucketSum += offsetUs;
  ++s.bucketN;
  if (now - s.bucketStartNs >= 5'000'000'000LL && s.bucketN > 0) {
    s.trend.emplace_back(static_cast<double>(now - s.firstNs) / 1e9,
                         s.bucketSum / s.bucketN / 1000.0);
    s.bucketStartNs = now;
    s.bucketSum = 0;
    s.bucketN = 0;
    if (s.trend.size() > 400) s.trend.erase(s.trend.begin(), s.trend.begin() + 100);
  }
}

std::string PreviewPlayer::SyncJson() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  const SyncStats& s = sync_;
  if (s.count == 0) return "{}";
  double win = 0;
  double winMax = 0;
  for (const auto& x : s.window) {
    win += x.offsetUs;
    winMax = std::max(winMax, std::abs(x.offsetUs));
  }
  if (!s.window.empty()) win /= static_cast<double>(s.window.size());
  // Least squares slope of the 5 s means: ms per minute.
  double slope = 0;
  if (s.trend.size() >= 3) {
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double n = static_cast<double>(s.trend.size());
    for (const auto& p : s.trend) {
      sx += p.first;
      sy += p.second;
      sxx += p.first * p.first;
      sxy += p.first * p.second;
    }
    const double den = n * sxx - sx * sx;
    if (den > 0) slope = (n * sxy - sx * sy) / den * 60.0;
  }
  const double fps = timing_ ? timing_->fps() : 30;
  std::ostringstream o;
  o << "{\"offsetMs\":" << Num(win / 1000.0) << ",\"windowMaxAbsMs\":" << Num(winMax / 1000.0)
    << ",\"meanMs\":" << Num(s.sumUs / static_cast<double>(s.count) / 1000.0)
    << ",\"maxAbsMs\":" << Num(s.maxAbsUs / 1000.0) << ",\"driftMsPerMin\":" << Num(slope)
    << ",\"frames\":" << s.count << ",\"frameMs\":" << Num(1000.0 / fps)
    << ",\"trendPoints\":" << s.trend.size() << "}";
  return o.str();
}

void PreviewPlayer::EnsurePump() {
  std::lock_guard<std::mutex> lock(pumpMu_);
  if (pumpClosed_ || pump_.joinable()) return;
  pumpRun_.store(true);
  pump_ = std::thread([this] {
    while (pumpRun_.load()) {
      PumpOnce();
      std::unique_lock<std::mutex> lock(pumpWakeMu_);
      pumpWakeCv_.wait_for(lock,
                           std::chrono::microseconds(pumpIntervalUs_.load(std::memory_order_relaxed)),
                           [this] { return pumpWake_ || !pumpRun_.load(); });
      pumpWake_ = false;
    }
  });
}

void PreviewPlayer::StopPump() {
  std::thread t;
  {
    std::lock_guard<std::mutex> lock(pumpMu_);
    pumpClosed_ = true;
    pumpRun_.store(false);
    WakePump();
    t = std::move(pump_);
  }
  // Joined outside the lock: the pump thread may itself be inside EnsurePump.
  if (t.joinable()) {
    if (t.get_id() == std::this_thread::get_id()) {
      t.detach();
    } else {
      t.join();
    }
  }
}

void PreviewPlayer::SetDisplayLease(sherpa_onnx::codec::Lease lease) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  displayLease_ = std::move(lease);
}

bool PreviewPlayer::HoldsDisplayLease() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return static_cast<bool>(displayLease_);
}

VideoTrackInfo PreviewPlayer::TrackNow() const {
  if (live_) return live_->TrackSnapshot();
  if (entry_ && entry_->packets()) return entry_->packets()->track();
  return VideoTrackInfo{};
}

Status PreviewPlayer::AttachVideo(VideoRendererFactory make) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  pendingVideo_ = nullptr;
  videoBusy_ = Status::Ok();
  if (live_ && !live_->HasCodecConfig() &&
      live_->state() == VideoBufferState::Recording) {
    // No codec config yet: no renderer can be configured (no format
    // description, no csd) and the decoder choice needs the stream's codec and
    // size. The view waits; the pump makes its renderer when the config arrives.
    pendingVideo_ = std::move(make);
    VIDEO_LOGI("video.preview id=%s view waits for the live buffer's codec config",
               id_.c_str());
    EnsurePump();
    return Status::Ok();
  }
  return MakeVideoRenderer(make);
}

bool PreviewPlayer::videoWaitsForConfig() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return static_cast<bool>(pendingVideo_) && videoBusy_.ok;
}

bool PreviewPlayer::videoWaitsForDecoder() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return static_cast<bool>(pendingVideo_) && !videoBusy_.ok;
}

void PreviewPlayer::AttachWaitingVideo() {
  if (!pendingVideo_) return;
  if (!videoBusy_.ok) {
    constexpr int64_t kBusyRetryNs = 250'000'000;
    const int64_t now = NowNs();
    if (lastBusyTryNs_ != 0 && now - lastBusyTryNs_ < kBusyRetryNs) return;
    lastBusyTryNs_ = now;
    VideoRendererFactory make = std::move(pendingVideo_);
    pendingVideo_ = nullptr;
    // Still all taken: it waits again.
    (void)MakeVideoRenderer(make);
    return;
  }
  if (!live_) return;
  if (live_->HasCodecConfig()) {
    VideoRendererFactory make = std::move(pendingVideo_);
    pendingVideo_ = nullptr;
    VIDEO_LOGI("video.preview id=%s codec config arrived: the view attaches",
               id_.c_str());
    (void)MakeVideoRenderer(make);
    return;
  }
  if (live_->state() != VideoBufferState::Recording) {
    // Finished without a single packet: there is nothing to show.
    pendingVideo_ = nullptr;
    VIDEO_LOGW("video.preview id=%s live buffer finished without a codec config",
               id_.c_str());
  }
}

bool PreviewPlayer::OutputTimestamp(int64_t* framePosition, int64_t* nanoTime) {
  if (!audio_ || !audio_->Timestamp(framePosition, nanoTime)) return false;
  // One from before the last flush (some AudioTracks report it for a while
  // after a seek) counts the frames played before the seek: anchored on it,
  // the clock stood still until that much was written again. A position past
  // what was written since the flush is one of those too.
  return *nanoTime >= audioFlushNs_ && *framePosition <= audio_->FramesWritten();
}

void PreviewPlayer::HandleAudioFailure() {
  if (!audioFailPending_.exchange(false)) return;
  if (!state_.audioPlayable) return;
  VIDEO_LOGW("video.preview id=%s sound output failed: %s %s", id_.c_str(),
             audioFail_.errorCode.c_str(), audioFail_.errorMessage.c_str());
  PreviewInput in;
  in.kind = PreviewInputKind::AudioFailed;
  in.status = audioFail_;
  Post(in, state_.positionUs, NowNs());
}

void PreviewPlayer::TrackUnderruns() {
  if (!audio_ || !state_.audioPlayable) return;
  const int64_t now = NowNs();
  if (lastUnderrunPollNs_ == 0 || now - lastUnderrunPollNs_ >= 100'000'000LL) {
    lastUnderrunPollNs_ = now;
    const int64_t own = audio_->UnderrunCount();
    outputCounts_ = own >= 0;
    if (outputCounts_) underruns_.store(ownUnderrunsBase_ + own);
  }
  if (outputCounts_) return;
  // An output without a count of its own: it played everything written to it
  // while playing, before the sound's end (a live tail whose sound stopped, a
  // feeder that could not keep up), and nothing new came for 50 ms (the
  // clock passing the newest sound for a moment, just before the next write,
  // does not count). One per episode: it ends when more is written.
  if (state_.state != PreviewState::Playing || state_.audioEos) {
    drySinceNs_ = 0;
    return;
  }
  const int64_t written = audio_->FramesWritten();
  if (starved_) {
    if (written > starvedWritten_) starved_ = false;
    return;
  }
  if (written <= 0 || !audio_->PlayedOut()) {
    drySinceNs_ = 0;
    return;
  }
  if (drySinceNs_ == 0 || written != dryWritten_) {
    drySinceNs_ = now;
    dryWritten_ = written;
    return;
  }
  constexpr int64_t kDryNs = 50'000'000;
  if (now - drySinceNs_ >= kDryNs) {
    starved_ = true;
    starvedWritten_ = written;
    ++countedUnderruns_;
    underruns_.store(countedUnderruns_);
    VIDEO_LOGW("video.preview id=%s audio underrun %lld at %lld us", id_.c_str(),
               static_cast<long long>(countedUnderruns_),
               static_cast<long long>(state_.positionUs));
  }
}

bool PreviewPlayer::IsDecoderUnavailable(const Status& st) {
  return st.errorCode == kErrDecoderUnavailable || st.errorCode == kErrSwDecoderDisabled;
}

void PreviewPlayer::ReportVideoUnavailable(const Status& st) {
  if (st.ok || !IsDecoderUnavailable(st) || !videoUnavailable_.ok) return;
  videoUnavailable_ = st;
  PreviewInput in;
  in.kind = PreviewInputKind::RendererUnavailable;
  in.status = st;
  Post(in, state_.positionUs, NowNs());
}

Status PreviewPlayer::MakeVideoRenderer(const VideoRendererFactory& make) {
  Status st = Status::Ok();
  std::unique_ptr<IVideoRenderer> r = MakeOnDisplayPlan(TrackNow(), make, &st);
  if (!r) {
    if (st.ok) st = Status::Fail(kErrPreviewRenderFailed, "no renderer");
    if (st.errorCode == kErrPreviewDecoderBusy) {
      // Every decoder it may use is taken: the view waits for one.
      if (videoBusy_.ok) {
        VIDEO_LOGW("video.preview id=%s view waits for a display decoder: %s", id_.c_str(),
                   st.errorMessage.c_str());
      }
      pendingVideo_ = make;
      videoBusy_ = st;
      if (lastBusyTryNs_ == 0) lastBusyTryNs_ = NowNs();
      EnsurePump();
      return st;
    }
    VIDEO_LOGW("video.preview id=%s no renderer for the view: %s %s", id_.c_str(),
               st.errorCode.c_str(), st.errorMessage.c_str());
    ReportVideoUnavailable(st);
    return st;
  }
  if (!videoBusy_.ok) {
    VIDEO_LOGI("video.preview id=%s a display decoder is free: the view attaches",
               id_.c_str());
  }
  videoBusy_ = Status::Ok();
  videoUnavailable_ = Status::Ok();
  lastBusyTryNs_ = 0;
  vfeed_.reset();
  // The readout names the display plan's decoder (`displayDecision_`).
  platformDecoder_.clear();
  ownedVideo_ = std::move(r);
  video_ = ownedVideo_.get();
  video_->SetPumpWake([this] { WakePump(); });
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

std::unique_ptr<IVideoRenderer> PreviewPlayer::MakeOnDisplayPlan(
    const VideoTrackInfo& track, const VideoRendererFactory& make, Status* st) {
  *st = Status::Ok();
  if (!make) {
    *st = Status::Fail(kErrPreviewRenderFailed, "no renderer");
    return nullptr;
  }
  if (!entry_ || !entry_->packets()) return make(nullptr, track, st);
  // The decoder is chosen for this track: a live buffer's codec and size are
  // known once its producer set the codec config.
  const auto req = MakeDisplayRequest(
      track,
      sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
          sherpa_onnx::codec::Use::Display, opts_.decodePolicy,
          entry_->decodePolicy()),
      id_);
  displayPlan_ = sherpa_onnx::codec::MakePlan(
      req, sherpa_onnx::codec::CodecCatalog::Instance());
  displayLease_.Reset();
  std::vector<const sherpa_onnx::codec::PlanStep*> order;
  // A preview that already switched decoders starts on the one that works.
  for (const auto& step : displayPlan_.steps) {
    if (step.provider && step.provider->name == fallbackProvider_) {
      order.push_back(&step);
    }
  }
  for (const auto& step : displayPlan_.steps) {
    if (step.provider && step.provider->name != fallbackProvider_) {
      order.push_back(&step);
    }
  }
  auto& arbiter = sherpa_onnx::codec::CodecArbiter::Instance();
  Status failure = Status::Ok();
  std::string full;
  for (const auto* step : order) {
    auto lease = arbiter.TryAcquire(step->resource, id_);
    if (!lease.ok()) {
      std::string holders;
      for (const auto& h : arbiter.Holders(step->resource)) {
        if (!holders.empty()) holders += ",";
        holders += h;
      }
      if (!full.empty()) full += "; ";
      full += step->provider->name + " (" +
              sherpa_onnx::codec::ResourceName(step->resource) +
              " holders=" + holders + ")";
      continue;
    }
    Status madeSt = Status::Ok();
    auto made = make(step->provider, track, &madeSt);
    if (!made) {
      VIDEO_LOGW("video.preview decoder %s cannot open this stream: %s",
                 step->provider->name.c_str(), madeSt.errorMessage.c_str());
      failure = madeSt;
      continue;
    }
    SetDisplayLease(std::move(lease.value));
    displayDecision_ = sherpa_onnx::codec::Decision();
    displayDecision_.tier = step->provider->tier;
    displayDecision_.origin = step->provider->origin;
    displayDecision_.provider = step->provider->name;
    displayFallback_.MarkTried(step->provider->name);
    VIDEO_LOGI("video.preview decoder=%s tier=%s", step->provider->name.c_str(),
               step->provider->tier != sherpa_onnx::codec::Tier::Software
                   ? "hardware"
                   : "software");
    return made;
  }
  if (!full.empty()) {
    // A decoder that could show the stream is taken (budget `hwVideoDisplay`,
    // or the software decode slot): the view waits for one.
    *st = Status::Fail(kErrPreviewDecoderBusy, "display decoder busy: " + full);
    return nullptr;
  }
  if (!order.empty() && !failure.ok) {
    *st = failure;
    return nullptr;
  }
  // No catalog row: the platform's default decoder, as before.
  return make(nullptr, track, st);
}

void PreviewPlayer::SettleSeekWithoutView() {
  // A seek waiting for its frame gets none from a view that went: it ends
  // where it was going (as without a view), so the command's promise settles.
  if (state_.state != PreviewState::Seeking) return;
  PreviewInput shown;
  shown.kind = PreviewInputKind::FirstFrameShown;
  shown.gen = state_.gen;
  shown.tUs = state_.pendingSeekUs;
  shown.shownPtsUs = state_.pendingSeekUs;
  Post(shown, state_.pendingSeekUs, NowNs());
}

void PreviewPlayer::DetachVideoRenderer() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  pendingVideo_ = nullptr;
  videoBusy_ = Status::Ok();
  rendererFailPending_.store(false);
  if (video_ != nullptr || ownedVideo_ || vfeed_) {
    PreviewInput in;
    in.kind = PreviewInputKind::SurfaceDetached;
    Post(in, state_.positionUs, NowNs());
    vfeed_.reset();
    video_ = nullptr;
    // A compositor gives the view back on its render thread before this returns.
    CloseHeld(ownedVideo_);
    SettleSeekWithoutView();
  }
  usingCompositor_ = false;
  compositorFactory_ = nullptr;
  platformFactory_ = nullptr;
  platformDecoder_.clear();
  // The decoder is closed: its slot in the arbiter goes back to the pool so a
  // second preview can use the hardware decoder while this view is detached.
  displayLease_.Reset();
#ifdef __ANDROID__
  // The window reference from nativeAttachSurface ends with the renderer.
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
#endif
}

#ifdef __ANDROID__
std::unique_ptr<IVideoRenderer> PreviewPlayer::MakeSurfaceRenderer(
    const sherpa_onnx::codec::Provider* provider, const VideoTrackInfo& track,
    Status* st) {
  if (provider != nullptr &&
      provider->origin == sherpa_onnx::codec::Origin::Bundled) {
    // The bundled FFmpeg decoder: CPU frames posted to the surface.
    auto r = std::make_unique<FfmpegSurfaceRenderer>();
    r->SetWindow(window_);
    r->SetRefreshHz(refreshHz_);
    *st = r->Configure(track);
    if (!st->ok) return nullptr;
    return r;
  }
  auto r = std::make_unique<MediaCodecSurfaceRenderer>();
  r->SetWindow(window_);
  r->SetRefreshHz(refreshHz_);
  if (provider != nullptr) r->SetAllowedCodecName(provider->name);
  *st = r->Configure(track);
  if (!st->ok) return nullptr;
  return r;
}

Status PreviewPlayer::AttachSurface(ANativeWindow* window, double refreshHz) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  framesSinceAttach_.store(0);
  refreshHz_ = refreshHz > 1 ? refreshHz : 60.0;
  vsync_->SetPeriod(static_cast<int64_t>(1e9 / refreshHz_));
  // A renderer still holding the previous window lets go of it first: the
  // next decoder can only connect to a window nothing else produces to.
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  window_ = AdoptWindow(window_, window, ANativeWindow_release);
  if (ResolvedRenderer() == RendererMode::Compositor && entry_ && entry_->packets() &&
      entry_->timeline() != nullptr) {
    // G6: the compositor draws into the window through EGL.
    ANativeWindow* w = window_;
    const CompositorBase base = compositorBase();
    auto factory = [w, base](bool softwareOnly) -> std::unique_ptr<IVideoRenderer> {
      CompositorOptions o;
      o.ownerKey = base.ownerKey;
      o.policy = base.policy;
      o.softwareOnly = softwareOnly;
      o.timeline = base.timeline;
      o.vsync = base.vsync;
      o.framing = base.framing;
      if (base.composition) {
        o.composition = base.composition();
        o.entry = base.entry;
      }
      o.textsJson = base.textsJson;
      o.outputRequest = base.outputRequest;
      o.dynamicRangeReason = base.dynamicRangeReason;
      auto vs = base.vsync;
      o.makePresenter = [w, vs](compose::GpuDevice* d) {
        return EglPreviewPresenter::Create(d, w, vs);
      };
      return std::make_unique<CompositorRenderer>(std::move(o));
    };
    return AttachCompositor(factory, [this]() { return AttachSurfacePlatform(); });
  }
  return AttachSurfacePlatform();
}

Status PreviewPlayer::AttachSurfacePlatform() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  // The view's renderer on the display plan (a live buffer without its codec
  // config waits for it; a view whose decoders are all taken waits for one).
  return AttachVideo([this](const sherpa_onnx::codec::Provider* provider,
                            const VideoTrackInfo& track, Status* st) {
    return MakeSurfaceRenderer(provider, track, st);
  });
}

/**
 * The renderer reported that its decoder cannot show the stream (a decoder
 * that never emits a frame, or a CPU render failure). Switch once to the
 * bundled FFmpeg decoder and resume at the current position; otherwise
 * report the generic renderer failure.
 */
void PreviewPlayer::HandleRendererFailure() {
  const std::string failed = displayDecision_.provider;
  const bool decoderProblem =
      rendererFail_.errorCode == kErrCodecUnsupported ||
      rendererFail_.errorCode == kErrDecodeFailed ||
      rendererFail_.errorCode == kErrDecoderUnavailable;
  const sherpa_onnx::codec::Provider* next = nullptr;
  if (decoderProblem && window_ != nullptr && entry_ && entry_->packets()) {
    next = displayFallback_.Next(displayPlan_, failed);
  }
  if (next != nullptr) {
    const VideoTrackInfo track = TrackNow();
    VIDEO_LOGW(
        "video.preview decoder=%s could not show this stream (%s), switching "
        "to %s",
        failed.c_str(), rendererFail_.errorMessage.c_str(), next->name.c_str());
    // Close the failed decoder before the next one opens (and before the
    // surface is touched by a different producer).
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    displayLease_.Reset();
    displaySlot_.Reset();
    const sherpa_onnx::codec::PlanStep* step = nullptr;
    for (const auto& s : displayPlan_.steps) {
      if (s.provider == next) step = &s;
    }
    if (step != nullptr) {
      auto lease = sherpa_onnx::codec::CodecArbiter::Instance().TryAcquire(
          step->resource, id_);
      if (lease.ok()) {
        Status st = Status::Ok();
        auto made = MakeSurfaceRenderer(next, track, &st);
        if (made) {
          SetDisplayLease(std::move(lease.value));
          displayDecision_ = sherpa_onnx::codec::Decision();
          displayDecision_.tier = next->tier;
          displayDecision_.origin = next->origin;
          displayDecision_.provider = next->name;
          displayDecision_.fellBack = true;
          fallbackProvider_ = next->name;
          ownedVideo_ = std::move(made);
          video_ = ownedVideo_.get();
          video_->SetPumpWake([this] { WakePump(); });
          PreviewInput in;
          in.kind = PreviewInputKind::SurfaceAttached;
          Post(in, state_.positionUs, NowNs());
          return;
        }
        VIDEO_LOGW("video.preview fallback decoder %s failed to open: %s",
                   next->name.c_str(), st.errorMessage.c_str());
      }
    }
  }
  if (decoderProblem && next == nullptr &&
      DisplayPolicy() == sherpa_onnx::codec::Policy::Hardware) {
    // `hardware` has no other decoder to switch to.
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    ReportVideoUnavailable(Status::Fail(
        kErrDecoderUnavailable,
        "the hardware decoder cannot show this stream (" + rendererFail_.errorMessage + ")"));
    return;
  }
  PreviewInput in;
  in.kind = PreviewInputKind::RendererFailed;
  Post(in, state_.positionUs, NowNs());
}

void PreviewPlayer::DetachSurface() { DetachVideoRenderer(); }

void PreviewPlayer::SetRefreshHz(double hz) {
  refreshHz_ = hz > 1 ? hz : 60.0;
  vsync_->SetPeriod(static_cast<int64_t>(1e9 / refreshHz_));
  auto* s = dynamic_cast<MediaCodecSurfaceRenderer*>(video_);
  if (s) s->SetRefreshHz(refreshHz_);
}
#endif

PreviewRegistry& PreviewRegistry::Instance() {
  static PreviewRegistry inst;
  return inst;
}

std::shared_ptr<PreviewPlayer> PreviewRegistry::Create(
    std::shared_ptr<VideoEntry> entry, PreviewPlayerOptions opts) {
  auto p = std::make_shared<PreviewPlayer>("vprev_" + UuidV4(), std::move(entry),
                                           std::move(opts));
  std::lock_guard<std::mutex> lock(mu_);
  map_[p->id()] = p;
  return p;
}

std::shared_ptr<PreviewPlayer> PreviewRegistry::Get(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = map_.find(id);
  return it == map_.end() ? nullptr : it->second;
}

bool PreviewRegistry::Release(const std::string& id) {
  std::shared_ptr<PreviewPlayer> p;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return false;
    p = it->second;
    map_.erase(it);
  }
  if (p) {
    p->StopPump();
    PreviewInput in;
    in.kind = PreviewInputKind::Release;
    p->Post(in, p->state().positionUs);
  }
  return true;
}

std::vector<std::string> PreviewRegistry::Ids() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::string> out;
  out.reserve(map_.size());
  for (const auto& kv : map_) out.push_back(kv.first);
  return out;
}

void PreviewRegistry::NotifyAppBackground(bool suspends) {
  std::vector<std::shared_ptr<PreviewPlayer>> players;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& kv : map_) players.push_back(kv.second);
  }
  for (const auto& p : players) p->AppLifecycle(true, suspends);
}

void PreviewRegistry::NotifyAppForeground() {
  std::vector<std::shared_ptr<PreviewPlayer>> players;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& kv : map_) players.push_back(kv.second);
  }
  for (const auto& p : players) p->AppLifecycle(false, false);
}

void PreviewRegistry::NotifyAudioInterrupted(const std::string& reason) {
  std::vector<std::shared_ptr<PreviewPlayer>> players;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& kv : map_) players.push_back(kv.second);
  }
  for (const auto& p : players) {
    if (p->audioRenderer() != nullptr && p->state().audioPlayable) {
      p->AudioInterrupted(reason);
    }
  }
}

void PreviewRegistry::SetEventSink(EventFn fn) {
  std::lock_guard<std::mutex> lock(mu_);
  events_ = std::move(fn);
}

void PreviewRegistry::Emit(const std::string& type, const std::string& playerId,
                           const std::string& json) {
  EventFn fn;
  {
    std::lock_guard<std::mutex> lock(mu_);
    fn = events_;
  }
  if (fn) fn(type, playerId, json);
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
