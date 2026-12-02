#include "preview/PlaybackController.h"

#include "VideoLog.h"

#include <algorithm>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace preview {
namespace {

PreviewEffect Eff(PreviewEffectKind k) {
  PreviewEffect e;
  e.kind = k;
  return e;
}

HandleResult Illegal(const ControllerState& s, PreviewInputKind kind) {
  HandleResult r;
  r.state = s;
  const std::string msg =
      std::string("cannot ") + PreviewInputKindName(kind) + " in state " +
      PreviewStateName(s.state);
  VIDEO_LOGW("video.preview.reject input=%s state=%s", PreviewInputKindName(kind),
             PreviewStateName(s.state));
  r.status = Status::Fail(kErrPreviewInvalidState, msg);
  return r;
}

HandleResult Ok(ControllerState s, std::vector<PreviewEffect> fx,
                PreviewState from) {
  HandleResult r;
  if (s.state != from) {
    PreviewEffect e = Eff(PreviewEffectKind::EmitStateChanged);
    e.message = PreviewStateName(from);
    e.code = PreviewStateName(s.state);
    fx.insert(fx.begin(), e);
    VIDEO_LOGI("video.preview.state %s -> %s", PreviewStateName(from),
               PreviewStateName(s.state));
  }
  r.state = std::move(s);
  r.effects = std::move(fx);
  return r;
}

bool Active(PreviewState s) {
  return s != PreviewState::Idle && s != PreviewState::Released &&
         s != PreviewState::Error;
}

// Whether a seek the player starts itself (a view attaching, a decoder retry,
// an eviction) plays on afterwards: the preview was playing, or the seek or
// buffering it was in was going to resume. The resumeAfter an earlier seek
// left behind does not count once the preview paused.
bool WasPlaying(const ControllerState& s, PreviewState from) {
  return from == PreviewState::Playing ||
         ((from == PreviewState::Seeking || from == PreviewState::Buffering) &&
          s.resumeAfter);
}

int64_t ClampLive(const ControllerState& s, int64_t t, const char** reason) {
  *reason = nullptr;
  if (t < s.seekableStartUs) {
    *reason = "beforeStart";
    return s.seekableStartUs;
  }
  if (s.isRecording) {
    // A live ring shorter than the target latency: its oldest frame, not a
    // time it no longer holds.
    const int64_t edge = std::max(s.liveEdgeUs - s.liveTargetLatencyUs,
                                  s.seekableStartUs);
    if (t > edge) {
      *reason = "afterLiveEdge";
      return edge;
    }
  } else if (t > s.seekableEndUs && s.seekableEndUs > s.seekableStartUs) {
    *reason = "afterLiveEdge";
    return s.seekableEndUs;
  }
  return t;
}

bool EndReached(const ControllerState& s) {
  const bool noSound = s.noAudio || !s.audioPlayable;
  // The feeder is done up to a few hundred ms ahead of the speaker: pausing the output
  // at its last write would cut that tail off. So the sound ends the clip only once the
  // output played what it holds, whether the picture ended before it or there is none.
  const bool soundOut = s.audioEos && s.audioDrained;
  if (s.videoEos) return noSound || soundOut;
  return s.noVideoRenderer && soundOut;
}

HandleResult EndPlayback(ControllerState s, int64_t nowMediaUs,
                         PreviewState from, bool resolvePlay) {
  s.state = PreviewState::Ended;
  std::vector<PreviewEffect> fx;
  PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
  clk.rate = 0;
  clk.tUs = nowMediaUs;
  fx.push_back(clk);
  fx.push_back(Eff(PreviewEffectKind::AudioPause));
  if (resolvePlay) fx.push_back(Eff(PreviewEffectKind::ResolvePlay));
  fx.push_back(Eff(PreviewEffectKind::EmitEnded));
  return Ok(s, std::move(fx), from);
}

// `userSeek`: a seek command (seekTo / seekBy / stepFrame / seekToLiveEdge),
// whose target is the request of the seek result. A seek the player starts
// while one runs (a view attaching, a decoder retry, an eviction) carries that
// request over: the command's result comes from the frame it then shows.
HandleResult BeginSeek(ControllerState s, int64_t t, SeekMode mode,
                       bool resumeAfter, PreviewState from,
                       bool userSeek = false, bool loopRestart = false) {
  const char* reason = nullptr;
  const int64_t clamped = ClampLive(s, t, &reason);
  if (userSeek || from != PreviewState::Seeking) {
    s.seekRequestedUs = t;
    s.seekClamped = reason != nullptr;
  } else if (reason != nullptr) {
    s.seekClamped = true;
  }
  s.gen += 1;
  s.resumeAfter = resumeAfter;
  s.pendingSeekUs = clamped;
  s.pendingSeekMode = mode;
  s.state = PreviewState::Seeking;
  s.videoEos = false;
  s.audioEos = false;
  s.audioDrained = false;
  s.atLiveEdge = false;
  s.positionUs = clamped;
  // The seek flushes the outputs and feeds them again.
  s.refeedOnStart = false;
  std::vector<PreviewEffect> fx;
  if (reason) {
    PreviewEffect c = Eff(PreviewEffectKind::EmitSeekClamped);
    c.tUs = t;
    c.actualUs = clamped;
    c.message = reason;
    fx.push_back(c);
  }
  PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
  clk.rate = 0;
  clk.tUs = clamped;
  fx.push_back(clk);
  PreviewEffect flush = Eff(PreviewEffectKind::FlushAll);
  flush.gen = s.gen;
  flush.loopRestart = loopRestart;
  fx.push_back(flush);
  PreviewEffect feed = Eff(PreviewEffectKind::StartFeed);
  feed.tUs = clamped;
  feed.mode = mode;
  feed.gen = s.gen;
  feed.resumeAfter = resumeAfter;
  feed.loopRestart = loopRestart;
  fx.push_back(feed);
  return Ok(s, std::move(fx), from);
}

// A newer seek command replaced the running one (`before`): its result is
// `superseded`, with the position the newer one goes to.
void Supersede(const ControllerState& before, HandleResult* inner) {
  PreviewEffect e = Eff(PreviewEffectKind::EmitSuperseded);
  e.tUs = before.seekRequestedUs;
  e.actualUs = inner->state.positionUs;
  e.code = "superseded";
  e.mode = before.pendingSeekMode;
  inner->effects.insert(inner->effects.begin(), e);
}

// Out of buffering: playing on (the clock runs again) or paused, as it was
// going to.
HandleResult LeaveBuffering(ControllerState s, int64_t nowMediaUs,
                            PreviewState from) {
  std::vector<PreviewEffect> fx;
  // The end of the picture and of the sound came while it held (they are
  // only acted on while playing): it ends (or loops) now. Playing on, no
  // input was left to end it and the clock ran past the end for good.
  if (s.resumeAfter && EndReached(s)) {
    if (s.loop) {
      return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from, false, true);
    }
    return EndPlayback(s, nowMediaUs, from, /*resolvePlay=*/false);
  }
  if (s.resumeAfter && s.refeedOnStart) {
    // The output may have lost what it held: on from the position, fed again.
    HandleResult r = BeginSeek(s, nowMediaUs, SeekMode::Accurate, true, from);
    r.state.atLiveEdge = s.atLiveEdge;
    return r;
  }
  if (s.resumeAfter) {
    s.state = PreviewState::Playing;
    PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
    clk.rate = 1;
    clk.tUs = nowMediaUs;
    fx.push_back(clk);
    fx.push_back(Eff(PreviewEffectKind::AudioStart));
  } else {
    s.state = PreviewState::Paused;
  }
  return Ok(s, std::move(fx), from);
}

HandleResult Unchanged(const ControllerState& s) {
  HandleResult r;
  r.state = s;
  return r;
}

// The sound output may have lost what it held (`reset`: the platform says it
// flushed it) or may not run (the app is back from the background with a
// start pending or a clock standing still). A preview that plays, or is going
// to, starts its output again where it is: a seek there flushes it, feeds it
// again and changes the clock's rate once. Setting the rate alone left the
// output stopped for good after iOS suspended the app while a start was
// pending. After a reset any other preview seeks on its next start; a paused
// output that was not reset starts after the return as it is.
HandleResult RestartOutput(ControllerState s, bool reset, bool clockStalled,
                           int64_t nowMediaUs, PreviewState from) {
  if (from == PreviewState::Playing && (reset || clockStalled)) {
    HandleResult r = BeginSeek(s, nowMediaUs, SeekMode::Accurate, true, from);
    r.state.atLiveEdge = s.atLiveEdge;
    return r;
  }
  if (from == PreviewState::Seeking && s.resumeAfter) {
    // The running seek starts over at its target; its command carries over.
    HandleResult r = BeginSeek(s, s.pendingSeekUs, s.pendingSeekMode, true, from);
    r.state.atLiveEdge = s.atLiveEdge;
    return r;
  }
  if (reset && from != PreviewState::Playing && s.audioPlayable) s.refeedOnStart = true;
  return Unchanged(s);
}

}  // namespace

int64_t PlaybackController::StartPosition(const ControllerState& s,
                                          const ControllerConfig& c,
                                          bool* following) {
  *following = false;
  const int64_t start = s.seekableStartUs;
  const int64_t end = s.seekableEndUs > start ? s.seekableEndUs : start;
  if (s.isLive && s.isRecording) {
    if (!c.liveStartAtEdge) return start;
    *following = true;
    const int64_t edge = s.liveEdgeUs > start ? s.liveEdgeUs : start;
    const int64_t t = edge - s.liveTargetLatencyUs;
    return t < start ? start : t;
  }
  if (c.startAtUs < start) return start;
  if (c.startAtUs > end) return end;
  return c.startAtUs;
}

HandleResult PlaybackController::Handle(const ControllerState& in,
                                        const PreviewInput& input,
                                        int64_t nowMediaUs, int64_t nowNs) {
  ControllerState s = in;
  const PreviewState from = s.state;

  if (from == PreviewState::Released &&
      input.kind != PreviewInputKind::Release) {
    HandleResult r;
    r.state = s;
    r.status = Status::Fail(kErrPreviewDestroyed, "destroyed");
    return r;
  }
  if (from == PreviewState::Error && input.kind != PreviewInputKind::Release) {
    return Illegal(s, input.kind);
  }

  switch (input.kind) {
    case PreviewInputKind::Prepare: {
      if (from != PreviewState::Idle) return Illegal(s, input.kind);
      s.state = PreviewState::Preparing;
      std::vector<PreviewEffect> fx;
      fx.push_back(Eff(PreviewEffectKind::OpenReaders));
      fx.push_back(Eff(PreviewEffectKind::ConfigureAudio));
      if (s.videoAttached) {
        fx.push_back(Eff(PreviewEffectKind::RequestDecoder));
      }
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Prepared: {
      if (from != PreviewState::Preparing) return Illegal(s, input.kind);
      s.state = PreviewState::Ready;
      std::vector<PreviewEffect> fx;
      if (s.videoAttached) {
        fx.push_back(Eff(PreviewEffectKind::EmitFirstFrame));
      }
      fx.push_back(Eff(PreviewEffectKind::ResolveCreate));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Play: {
      // A play of its own: the background's hold is over.
      s.resumeOnForeground = false;
      s.resumeAtLiveEdge = false;
      if (from == PreviewState::Ended) {
        return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from);
      }
      if (from == PreviewState::Seeking || from == PreviewState::Buffering) {
        s.resumeAfter = true;
        std::vector<PreviewEffect> fx;
        fx.push_back(Eff(PreviewEffectKind::ResolvePlay));
        return Ok(s, std::move(fx), from);
      }
      if (from == PreviewState::Playing) {
        // Already playing: nothing to change, the call succeeds.
        std::vector<PreviewEffect> fx;
        fx.push_back(Eff(PreviewEffectKind::ResolvePlay));
        return Ok(s, std::move(fx), from);
      }
      if (from != PreviewState::Ready && from != PreviewState::Paused) {
        return Illegal(s, input.kind);
      }
      // The end can arrive while paused (the audio still drained after the
      // last frame): playing from there ends or loops at once.
      if (from == PreviewState::Paused && EndReached(s)) {
        if (s.loop) {
          return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from);
        }
        return EndPlayback(s, nowMediaUs, from, /*resolvePlay=*/true);
      }
      if (s.refeedOnStart) {
        // The output may have lost what it held while the app was in the
        // background: it plays from the position after a seek there.
        HandleResult r = BeginSeek(s, nowMediaUs, SeekMode::Accurate, true, from);
        r.state.atLiveEdge = s.atLiveEdge && s.isRecording;
        r.effects.push_back(Eff(PreviewEffectKind::ResolvePlay));
        return r;
      }
      // Following the edge stays as it was: it starts at the edge (the start
      // or seekToLiveEdge) and ends with a pause or a seek elsewhere.
      s.state = PreviewState::Playing;
      s.atLiveEdge = s.atLiveEdge && s.isRecording;
      std::vector<PreviewEffect> fx;
      // Nothing was fed yet (no view attached and no seek since the prepare):
      // the feeds start where the preview stands, so the sound plays without
      // a view. Before, the clock waited for sound no feeder wrote.
      if (from == PreviewState::Ready && s.gen == 0 && !s.videoAttached) {
        s.gen += 1;
        PreviewEffect flush = Eff(PreviewEffectKind::FlushAll);
        flush.gen = s.gen;
        fx.push_back(flush);
        PreviewEffect feed = Eff(PreviewEffectKind::StartFeed);
        feed.tUs = s.positionUs;
        feed.mode = SeekMode::Accurate;
        feed.gen = s.gen;
        feed.resumeAfter = true;
        fx.push_back(feed);
      }
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 1;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioStart));
      fx.push_back(Eff(PreviewEffectKind::ResolvePlay));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Pause: {
      // Paused on purpose: it stays paused when the app comes back.
      s.resumeOnForeground = false;
      s.resumeAtLiveEdge = false;
      if (from == PreviewState::Seeking) {
        s.resumeAfter = false;
        std::vector<PreviewEffect> fx;
        fx.push_back(Eff(PreviewEffectKind::ResolvePause));
        return Ok(s, std::move(fx), from);
      }
      // Not playing (ready, paused or ended): nothing to change, the call
      // succeeds.
      if (from == PreviewState::Ready || from == PreviewState::Paused ||
          from == PreviewState::Ended) {
        std::vector<PreviewEffect> fx;
        fx.push_back(Eff(PreviewEffectKind::ResolvePause));
        return Ok(s, std::move(fx), from);
      }
      // Buffering already holds the clock and the sound: paused at once, and
      // frames arriving later do not start it.
      if (from != PreviewState::Playing && from != PreviewState::Buffering) {
        return Illegal(s, input.kind);
      }
      s.state = PreviewState::Paused;
      s.resumeAfter = false;
      s.atLiveEdge = false;
      std::vector<PreviewEffect> fx;
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 0;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioPause));
      fx.push_back(Eff(PreviewEffectKind::ResolvePause));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Seek: {
      if (from == PreviewState::Idle || from == PreviewState::Preparing ||
          from == PreviewState::Released) {
        return Illegal(s, input.kind);
      }
      const bool resume = WasPlaying(s, from);
      HandleResult inner =
          BeginSeek(s, input.tUs, input.mode, resume, from, /*userSeek=*/true);
      if (from == PreviewState::Seeking) Supersede(s, &inner);
      return inner;
    }
    case PreviewInputKind::SeekLiveEdge: {
      if (!s.isLive) return Illegal(s, input.kind);
      const int64_t t = s.liveEdgeUs - s.liveTargetLatencyUs;
      const bool resume = WasPlaying(s, from);
      auto inner =
          BeginSeek(s, t, SeekMode::Accurate, resume, from, /*userSeek=*/true);
      // The request is the edge; it goes the target latency behind it.
      inner.state.seekRequestedUs = s.liveEdgeUs;
      inner.state.atLiveEdge = true;
      if (from == PreviewState::Seeking) Supersede(s, &inner);
      return inner;
    }
    case PreviewInputKind::FirstFrameShown: {
      if (from != PreviewState::Seeking && from != PreviewState::Preparing) {
        return Illegal(s, input.kind);
      }
      if (input.gen != s.gen) {
        HandleResult r;
        r.state = s;
        return r;
      }
      s.positionUs = input.shownPtsUs != 0 ? input.shownPtsUs : input.tUs;
      std::vector<PreviewEffect> fx;
      if (from == PreviewState::Preparing) {
        s.state = PreviewState::Ready;
        fx.push_back(Eff(PreviewEffectKind::EmitFirstFrame));
        fx.push_back(Eff(PreviewEffectKind::ResolveCreate));
        return Ok(s, std::move(fx), from);
      }
      s.state = s.resumeAfter ? PreviewState::Playing : PreviewState::Paused;
      s.videoEos = false;
      // audioEos stays: seeking past the end of the audio track makes the
      // feeder report EOS before the first picture, and it reports it only once.
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = s.resumeAfter ? 1 : 0;
      clk.tUs = s.positionUs;
      fx.push_back(clk);
      if (s.resumeAfter) {
        fx.push_back(Eff(PreviewEffectKind::AudioStart));
      }
      PreviewEffect done = Eff(PreviewEffectKind::EmitSeekCompleted);
      done.tUs = s.seekRequestedUs;
      done.actualUs = s.positionUs;
      done.code = s.seekClamped ? "clamped" : "completed";
      done.mode = s.pendingSeekMode;
      fx.push_back(done);
      PreviewEffect resolve = done;
      resolve.kind = PreviewEffectKind::ResolveSeek;
      fx.push_back(resolve);
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::DataStarved: {
      // The newest frame of a recording live buffer is due: the clock holds
      // there (`nowMediaUs`) until more arrives.
      if (from != PreviewState::Playing) return Illegal(s, input.kind);
      s.state = PreviewState::Buffering;
      s.resumeAfter = true;
      s.positionUs = nowMediaUs;
      std::vector<PreviewEffect> fx;
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 0;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioPause));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::DataAvailable: {
      if (from != PreviewState::Buffering) return Illegal(s, input.kind);
      return LeaveBuffering(s, nowMediaUs, from);
    }
    case PreviewInputKind::VideoEos:
      s.videoEos = true;
      break;
    case PreviewInputKind::AudioEos:
      // The feeder reports its end once per start. An EOS of an earlier run
      // (older generation) says nothing about the current one.
      if (input.gen != 0 && input.gen != s.gen) {
        HandleResult stale;
        stale.state = s;
        return stale;
      }
      s.audioEos = true;
      break;
    case PreviewInputKind::AudioDrained:
      if (input.gen != 0 && input.gen != s.gen) {
        HandleResult stale;
        stale.state = s;
        return stale;
      }
      s.audioDrained = true;
      break;
    case PreviewInputKind::StepFrame: {
      if (from != PreviewState::Paused && from != PreviewState::Ready &&
          from != PreviewState::Playing && from != PreviewState::Seeking &&
          from != PreviewState::Buffering) {
        return Illegal(s, input.kind);
      }
      const int64_t target =
          input.hasTarget
              ? input.tUs
              : (input.stepDir < 0 ? nowMediaUs - 1 : nowMediaUs + 1);
      HandleResult inner = BeginSeek(s, target, SeekMode::Accurate, false, from,
                                     /*userSeek=*/true);
      if (from == PreviewState::Seeking) Supersede(s, &inner);
      return inner;
    }
    case PreviewInputKind::AudioFailed: {
      if (!Active(from)) return Illegal(s, input.kind);
      s.audioPlayable = false;
      s.noAudio = true;
      std::vector<PreviewEffect> fx;
      fx.push_back(Eff(PreviewEffectKind::SwitchMonotonicClock));
      PreviewEffect ev = Eff(PreviewEffectKind::EmitAudioUnavailable);
      ev.code = input.status.errorCode;
      ev.message = input.status.errorMessage;
      ev.tUs = nowMediaUs;
      fx.push_back(ev);
      if (s.audioRequired) {
        s.state = PreviewState::Error;
        PreviewEffect err = Eff(PreviewEffectKind::EmitError);
        err.code = input.status.errorCode.empty() ? kErrPreviewAudioOutputFailed
                                                  : input.status.errorCode;
        err.message = input.status.errorMessage;
        fx.push_back(err);
      }
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Evicted: {
      // The live buffer dropped the data under the playhead (`input.range` is
      // what it holds now): on from its oldest keyframe, the play state kept.
      if (!Active(from)) return Illegal(s, input.kind);
      if (input.range.endUs > 0) {
        s.seekableStartUs = input.range.startUs;
        s.seekableEndUs = input.range.endUs;
      }
      const int64_t prev = nowMediaUs;
      const bool resume = WasPlaying(s, from);
      HandleResult inner =
          BeginSeek(s, s.seekableStartUs, SeekMode::Keyframe, resume, from);
      // A seek command that was running cannot reach its target any more.
      if (from == PreviewState::Seeking) inner.state.seekClamped = true;
      PreviewEffect ev = Eff(PreviewEffectKind::EmitPositionEvicted);
      ev.tUs = prev;
      ev.actualUs = inner.state.positionUs;
      inner.effects.insert(inner.effects.begin(), ev);
      return inner;
    }
    case PreviewInputKind::SurfaceDetached: {
      if (!Active(from)) return Illegal(s, input.kind);
      s.videoAttached = false;
      std::vector<PreviewEffect> fx;
      fx.push_back(Eff(PreviewEffectKind::ReleaseDecoder));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::SurfaceAttached: {
      if (!Active(from)) return Illegal(s, input.kind);
      s.videoAttached = true;
      const bool resume = WasPlaying(s, from);
      HandleResult inner =
          BeginSeek(s, nowMediaUs, SeekMode::Accurate, resume, from);
      // A view attaching is not a seek away from the live edge.
      inner.state.atLiveEdge = s.atLiveEdge;
      inner.effects.insert(inner.effects.begin(),
                           Eff(PreviewEffectKind::RequestDecoder));
      return inner;
    }
    case PreviewInputKind::AppBackground: {
      // Playing, or a seek or a hold that was going to play on: a seek that
      // runs into the background no longer starts playback there.
      if (!WasPlaying(s, from)) return Unchanged(s);
      // A preview that asked to keep playing keeps playing, unless the app is
      // suspended in the background (iOS without the `audio` background mode):
      // then it holds and plays on when the app is back.
      if (!s.pauseOnBackground && !input.suspends) return Unchanged(s);
      PreviewInput pause;
      pause.kind = PreviewInputKind::Pause;
      HandleResult r = Handle(s, pause, nowMediaUs, nowNs);
      if (r.status.ok && !s.pauseOnBackground) {
        r.state.resumeOnForeground = true;
        r.state.resumeAtLiveEdge = s.atLiveEdge;
      }
      return r;
    }
    case PreviewInputKind::AppForeground: {
      if (!Active(from) || from == PreviewState::Preparing) return Unchanged(s);
      if (s.resumeOnForeground) {
        const bool followed = s.resumeAtLiveEdge;
        s.resumeOnForeground = false;
        s.resumeAtLiveEdge = false;
        if (from == PreviewState::Paused || from == PreviewState::Seeking) {
          // Back to playing, with the output flushed and fed again: a seek
          // to the position (or to the target of the seek that ran), still
          // following the live edge if it did.
          const bool seeking = from == PreviewState::Seeking;
          HandleResult r =
              BeginSeek(s, seeking ? s.pendingSeekUs : nowMediaUs,
                        seeking ? s.pendingSeekMode : SeekMode::Accurate, true, from);
          r.state.atLiveEdge = followed && s.isRecording;
          return r;
        }
      }
      return RestartOutput(s, /*reset=*/false, input.clockStalled, nowMediaUs, from);
    }
    case PreviewInputKind::AudioOutputReset: {
      if (!Active(from) || from == PreviewState::Preparing) return Unchanged(s);
      return RestartOutput(s, /*reset=*/true, false, nowMediaUs, from);
    }
    case PreviewInputKind::RendererFailed: {
      if (!Active(from)) return Illegal(s, input.kind);
      const bool recent =
          s.lastRendererFailNs > 0 &&
          nowNs > 0 && nowNs - s.lastRendererFailNs < 5'000'000'000LL;
      s.rendererFailCount = recent ? s.rendererFailCount + 1 : 1;
      s.lastRendererFailNs = nowNs;
      if (s.rendererFailCount >= 2) {
        s.state = PreviewState::Error;
        std::vector<PreviewEffect> fx;
        PreviewEffect err = Eff(PreviewEffectKind::EmitError);
        // A decoder that could not go on says so (VIDEO_DECODE_*); any other renderer
        // failure is the generic one.
        const bool decodeError = input.status.errorCode.rfind("VIDEO_DECODE_", 0) == 0;
        err.code = decodeError ? input.status.errorCode : kErrPreviewRenderFailed;
        if (decodeError) err.message = input.status.errorMessage;
        fx.push_back(err);
        return Ok(s, std::move(fx), from);
      }
      const bool resume = WasPlaying(s, from);
      HandleResult restart =
          BeginSeek(s, nowMediaUs, SeekMode::Keyframe, resume, from);
      restart.state.atLiveEdge = s.atLiveEdge;
      return restart;
    }
    case PreviewInputKind::RendererUnavailable: {
      if (!Active(from)) return Illegal(s, input.kind);
      // Nothing can show the picture under the decode policy, and trying again
      // gives the same answer: the preview ends, its sound with it.
      s.state = PreviewState::Error;
      std::vector<PreviewEffect> fx;
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 0;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioPause));
      PreviewEffect err = Eff(PreviewEffectKind::EmitError);
      err.code = input.status.errorCode.empty() ? kErrDecoderUnavailable
                                                : input.status.errorCode;
      err.message = input.status.errorMessage;
      fx.push_back(err);
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::LiveUpdate: {
      if (!s.isLive) {
        HandleResult r;
        r.state = s;
        return r;
      }
      s.seekableStartUs = input.range.startUs;
      s.seekableEndUs = input.range.endUs;
      s.liveEdgeUs = input.tUs;
      // Following the edge and fallen behind it by more than the maximum
      // latency (a slow decode, a burst from the producer): back to the edge
      // minus the target latency, playing on.
      const int64_t lagUs = s.liveEdgeUs - nowMediaUs;
      if (from == PreviewState::Playing && s.isRecording && s.atLiveEdge &&
          lagUs > s.liveMaxLatencyUs) {
        HandleResult inner =
            BeginSeek(s, s.liveEdgeUs - s.liveTargetLatencyUs,
                      SeekMode::Accurate, /*resumeAfter=*/true, from);
        inner.state.atLiveEdge = true;
        PreviewEffect ev = Eff(PreviewEffectKind::EmitLiveEdgeResync);
        ev.tUs = lagUs;
        ev.actualUs = inner.state.positionUs;
        inner.effects.insert(inner.effects.begin(), ev);
        VIDEO_LOGI("video.preview.live resync lagUs=%lld toUs=%lld",
                   static_cast<long long>(lagUs),
                   static_cast<long long>(inner.state.positionUs));
        return inner;
      }
      HandleResult r;
      r.state = s;
      return r;
    }
    case PreviewInputKind::BufferFinished: {
      s.isRecording = false;
      s.seekableEndUs = input.tUs > 0 ? input.tUs : s.liveEdgeUs;
      // Held at the edge of a buffer that has now ended: play out to its end.
      if (from == PreviewState::Buffering) {
        return LeaveBuffering(s, nowMediaUs, from);
      }
      HandleResult r;
      r.state = s;
      return r;
    }
    case PreviewInputKind::Release: {
      if (from == PreviewState::Released) {
        HandleResult r;
        r.state = s;
        return r;
      }
      s.state = PreviewState::Released;
      std::vector<PreviewEffect> fx;
      PreviewEffect flush = Eff(PreviewEffectKind::FlushAll);
      s.gen += 1;
      flush.gen = s.gen;
      fx.push_back(flush);
      fx.push_back(Eff(PreviewEffectKind::ReleaseDecoder));
      return Ok(s, std::move(fx), from);
    }
  }

  const bool videoDone = s.videoEos || s.noVideoRenderer;
  if (from == PreviewState::Playing && EndReached(s)) {
    if (s.loop) {
      return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from, false, true);
    }
    return EndPlayback(s, nowMediaUs, from, /*resolvePlay=*/false);
  }

  HandleResult r;
  r.state = s;
  if (s.audioEos && !videoDone && from == PreviewState::Playing) {
    PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
    clk.rate = 1;
    clk.tUs = nowMediaUs;
    r.effects.push_back(clk);
  }
  return r;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
