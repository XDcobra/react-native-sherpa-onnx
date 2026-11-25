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

int64_t ClampLive(const ControllerState& s, int64_t t, const char** reason) {
  *reason = nullptr;
  if (t < s.seekableStartUs) {
    *reason = "beforeStart";
    return s.seekableStartUs;
  }
  if (s.isRecording) {
    const int64_t edge = s.liveEdgeUs - s.liveTargetLatencyUs;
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

HandleResult BeginSeek(ControllerState s, int64_t t, SeekMode mode,
                       bool resumeAfter, PreviewState from) {
  const char* reason = nullptr;
  const int64_t clamped = ClampLive(s, t, &reason);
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
  fx.push_back(flush);
  PreviewEffect feed = Eff(PreviewEffectKind::StartFeed);
  feed.tUs = clamped;
  feed.mode = mode;
  feed.gen = s.gen;
  feed.resumeAfter = resumeAfter;
  fx.push_back(feed);
  return Ok(s, std::move(fx), from);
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
    r.status = Status::Fail(kErrPreviewReleased, "released");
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
      if (from == PreviewState::Ended) {
        return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from);
      }
      if (from == PreviewState::Seeking || from == PreviewState::Buffering) {
        s.resumeAfter = true;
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
      // Following the edge stays as it was: it starts at the edge (the start
      // or seekToLiveEdge) and ends with a pause or a seek elsewhere.
      s.state = PreviewState::Playing;
      s.atLiveEdge = s.atLiveEdge && s.isRecording;
      std::vector<PreviewEffect> fx;
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 1;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioStart));
      fx.push_back(Eff(PreviewEffectKind::ResolvePlay));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Pause: {
      if (from == PreviewState::Seeking || from == PreviewState::Buffering) {
        s.resumeAfter = false;
        std::vector<PreviewEffect> fx;
        fx.push_back(Eff(PreviewEffectKind::ResolvePause));
        return Ok(s, std::move(fx), from);
      }
      if (from != PreviewState::Playing) return Illegal(s, input.kind);
      s.state = PreviewState::Paused;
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
      const bool resume = from == PreviewState::Playing ||
                          (from == PreviewState::Seeking && s.resumeAfter) ||
                          (from == PreviewState::Buffering && s.resumeAfter);
      if (from == PreviewState::Seeking) {
        HandleResult inner =
            BeginSeek(s, input.tUs, input.mode, resume, from);
        inner.effects.insert(inner.effects.begin(),
                             Eff(PreviewEffectKind::EmitSuperseded));
        return inner;
      }
      return BeginSeek(s, input.tUs, input.mode, resume, from);
    }
    case PreviewInputKind::SeekLiveEdge: {
      if (!s.isLive) return Illegal(s, input.kind);
      const int64_t t = s.liveEdgeUs - s.liveTargetLatencyUs;
      const bool resume = from == PreviewState::Playing || s.resumeAfter;
      auto inner = BeginSeek(s, t, SeekMode::Accurate, resume, from);
      inner.state.atLiveEdge = true;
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
      done.tUs = s.positionUs;
      done.actualUs = s.positionUs;
      fx.push_back(done);
      fx.push_back(Eff(PreviewEffectKind::ResolveSeek));
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::DataStarved: {
      if (from != PreviewState::Playing) return Illegal(s, input.kind);
      s.state = PreviewState::Buffering;
      s.resumeAfter = true;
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
      s.state = PreviewState::Playing;
      std::vector<PreviewEffect> fx;
      PreviewEffect clk = Eff(PreviewEffectKind::ClockSetRate);
      clk.rate = 1;
      clk.tUs = nowMediaUs;
      fx.push_back(clk);
      fx.push_back(Eff(PreviewEffectKind::AudioStart));
      return Ok(s, std::move(fx), from);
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
          from != PreviewState::Playing && from != PreviewState::Seeking) {
        return Illegal(s, input.kind);
      }
      const int64_t target =
          input.hasTarget
              ? input.tUs
              : (input.stepDir < 0 ? nowMediaUs - 1 : nowMediaUs + 1);
      HandleResult inner =
          BeginSeek(s, target, SeekMode::Accurate, false, from);
      if (from == PreviewState::Seeking) {
        inner.effects.insert(inner.effects.begin(),
                             Eff(PreviewEffectKind::EmitSuperseded));
      }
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
      fx.push_back(ev);
      if (s.audioRequired) {
        s.state = PreviewState::Error;
        fx.push_back(Eff(PreviewEffectKind::EmitError));
      }
      return Ok(s, std::move(fx), from);
    }
    case PreviewInputKind::Evicted: {
      if (!Active(from)) return Illegal(s, input.kind);
      const int64_t prev = nowMediaUs;
      const bool resume = from == PreviewState::Playing || s.resumeAfter;
      HandleResult inner =
          BeginSeek(s, s.seekableStartUs, SeekMode::Keyframe, resume, from);
      PreviewEffect ev = Eff(PreviewEffectKind::EmitPositionEvicted);
      ev.tUs = prev;
      ev.actualUs = s.seekableStartUs;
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
      const bool resume = from == PreviewState::Playing || s.resumeAfter;
      HandleResult inner =
          BeginSeek(s, nowMediaUs, SeekMode::Accurate, resume, from);
      // A view attaching is not a seek away from the live edge.
      inner.state.atLiveEdge = s.atLiveEdge;
      inner.effects.insert(inner.effects.begin(),
                           Eff(PreviewEffectKind::RequestDecoder));
      return inner;
    }
    case PreviewInputKind::AppBackground: {
      if (from != PreviewState::Playing || !s.pauseOnBackground) {
        HandleResult r;
        r.state = s;
        return r;
      }
      PreviewInput pause;
      pause.kind = PreviewInputKind::Pause;
      return Handle(s, pause, nowMediaUs, nowNs);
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
      const bool resume = from == PreviewState::Playing || s.resumeAfter;
      HandleResult restart =
          BeginSeek(s, nowMediaUs, SeekMode::Keyframe, resume, from);
      restart.state.atLiveEdge = s.atLiveEdge;
      return restart;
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
      return BeginSeek(s, s.seekableStartUs, SeekMode::Accurate, true, from);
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
