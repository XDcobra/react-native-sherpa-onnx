#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

enum class PreviewState : uint8_t {
  Idle = 0,
  Preparing,
  Ready,
  Playing,
  Paused,
  Seeking,
  Buffering,
  Ended,
  Error,
  Released,
};

inline const char* PreviewStateName(PreviewState s) {
  switch (s) {
    case PreviewState::Idle:
      return "idle";
    case PreviewState::Preparing:
      return "preparing";
    case PreviewState::Ready:
      return "ready";
    case PreviewState::Playing:
      return "playing";
    case PreviewState::Paused:
      return "paused";
    case PreviewState::Seeking:
      return "seeking";
    case PreviewState::Buffering:
      return "buffering";
    case PreviewState::Ended:
      return "ended";
    case PreviewState::Error:
      return "error";
    case PreviewState::Released:
      return "destroyed";
  }
  return "idle";
}

enum class PreviewInputKind : uint8_t {
  Prepare = 0,
  Prepared,
  Play,
  Pause,
  Seek,
  FirstFrameShown,
  DataStarved,
  DataAvailable,
  VideoEos,
  AudioEos,
  AudioDrained,
  StepFrame,
  AudioFailed,
  Evicted,
  SurfaceDetached,
  SurfaceAttached,
  AppBackground,
  RendererFailed,
  /**
   * No decoder can show the clip for the decode policy (`input.status` has the code):
   * not retried, the preview ends in `error`.
   */
  RendererUnavailable,
  BufferFinished,
  SeekLiveEdge,
  /** The live buffer's edge and seekable range now (the player checks them while it runs). */
  LiveUpdate,
  /**
   * The app is in the foreground again (iOS). A preview the background held
   * plays on from where it was, with its sound output flushed and fed again.
   */
  AppForeground,
  /**
   * The platform dropped what the sound output held (iOS: the renderer
   * flushed itself). A playing preview starts its output again where it is.
   */
  AudioOutputReset,
  Release,
};

inline const char* PreviewInputKindName(PreviewInputKind k) {
  switch (k) {
    case PreviewInputKind::Prepare:
      return "prepare";
    case PreviewInputKind::Prepared:
      return "prepared";
    case PreviewInputKind::Play:
      return "play";
    case PreviewInputKind::Pause:
      return "pause";
    case PreviewInputKind::Seek:
      return "seek";
    case PreviewInputKind::FirstFrameShown:
      return "firstFrameShown";
    case PreviewInputKind::DataStarved:
      return "dataStarved";
    case PreviewInputKind::DataAvailable:
      return "dataAvailable";
    case PreviewInputKind::VideoEos:
      return "videoEos";
    case PreviewInputKind::AudioEos:
      return "audioEos";
    case PreviewInputKind::AudioDrained:
      return "audioDrained";
    case PreviewInputKind::StepFrame:
      return "stepFrame";
    case PreviewInputKind::AudioFailed:
      return "audioFailed";
    case PreviewInputKind::Evicted:
      return "evicted";
    case PreviewInputKind::SurfaceDetached:
      return "surfaceDetached";
    case PreviewInputKind::SurfaceAttached:
      return "surfaceAttached";
    case PreviewInputKind::AppBackground:
      return "appBackground";
    case PreviewInputKind::RendererFailed:
      return "rendererFailed";
    case PreviewInputKind::RendererUnavailable:
      return "rendererUnavailable";
    case PreviewInputKind::BufferFinished:
      return "bufferFinished";
    case PreviewInputKind::SeekLiveEdge:
      return "seekToLiveEdge";
    case PreviewInputKind::LiveUpdate:
      return "liveUpdate";
    case PreviewInputKind::AppForeground:
      return "appForeground";
    case PreviewInputKind::AudioOutputReset:
      return "audioOutputReset";
    case PreviewInputKind::Release:
      return "release";
  }
  return "unknown";
}

enum class PreviewEffectKind : uint8_t {
  OpenReaders = 0,
  ConfigureAudio,
  RequestDecoder,
  ReleaseDecoder,
  ClockSetRate,
  AudioStart,
  AudioPause,
  FlushAll,
  StartFeed,
  EmitFirstFrame,
  EmitSeekCompleted,
  EmitSuperseded,
  EmitEnded,
  EmitError,
  EmitAudioUnavailable,
  EmitPositionEvicted,
  EmitSeekClamped,
  /** `liveEdgeResynced`: `tUs` is the lag that triggered it, `actualUs` the new position. */
  EmitLiveEdgeResync,
  EmitStateChanged,
  ResolveCreate,
  ResolvePlay,
  ResolvePause,
  ResolveSeek,
  SwitchMonotonicClock,
};

enum class AudioDecision : uint8_t {
  Track = 0,
  Absent,
  Unsupported,
  Off,
};

struct PreviewInput {
  PreviewInputKind kind = PreviewInputKind::Prepare;
  int64_t tUs = 0;
  bool hasTarget = false;
  SeekMode mode = SeekMode::Accurate;
  uint64_t gen = 0;
  int stepDir = 0;
  Status status;
  TimeRange range;
  int64_t shownPtsUs = 0;
  /**
   * AppBackground: the app is suspended in the background (iOS without the
   * `audio` background mode), so nothing can play there.
   */
  bool suspends = false;
  /** AppForeground: the clock was asked to run but stands still. */
  bool clockStalled = false;
};

/**
 * The seek effects (`EmitSeekCompleted`, `ResolveSeek`, `EmitSuperseded`)
 * carry the seek's result: `tUs` the request, `actualUs` where it went,
 * `code` its status (`completed`, `clamped`, `superseded`), `mode` its mode.
 */
struct PreviewEffect {
  PreviewEffectKind kind = PreviewEffectKind::OpenReaders;
  int64_t tUs = 0;
  double rate = 0;
  uint64_t gen = 0;
  SeekMode mode = SeekMode::Accurate;
  bool resumeAfter = false;
  /** FlushAll / StartFeed of the restart at the end of a loop (the sound may run on through it). */
  bool loopRestart = false;
  std::string code;
  std::string message;
  int64_t actualUs = 0;
};

struct ControllerConfig {
  bool audioRequired = false;
  bool audioOff = false;
  bool loop = false;
  bool pauseOnBackground = true;
  bool isLive = false;
  int64_t liveTargetLatencyUs = 1'000'000;
  int64_t liveMaxLatencyUs = 3'000'000;
  int64_t startAtUs = 0;
  bool liveStartAtEdge = true;
};

struct ControllerState {
  PreviewState state = PreviewState::Idle;
  bool resumeAfter = false;
  uint64_t gen = 0;
  int64_t positionUs = 0;
  bool videoAttached = false;
  bool audioPlayable = false;
  bool audioRequired = false;
  bool audioOff = false;
  bool loop = false;
  bool pauseOnBackground = true;
  bool atLiveEdge = false;
  bool isLive = false;
  bool isRecording = false;
  int rendererFailCount = 0;
  int64_t lastRendererFailNs = 0;
  bool videoEos = false;
  /** No video renderer is attached (view unmounted): no video end will ever arrive, so it counts as met. */
  bool noVideoRenderer = false;
  bool audioEos = false;
  /**
   * The output played everything the feeder wrote. The end of the clip waits for it
   * when the sound outlasts the picture (or there is no picture): pausing the output
   * at the feeder's last write would cut what it still buffers.
   */
  bool audioDrained = false;
  bool noAudio = false;
  int64_t seekableStartUs = 0;
  int64_t seekableEndUs = 0;
  int64_t liveEdgeUs = 0;
  int64_t liveTargetLatencyUs = 1'000'000;
  int64_t liveMaxLatencyUs = 3'000'000;
  AudioDecision audioDecision = AudioDecision::Track;
  int64_t pendingSeekUs = 0;
  SeekMode pendingSeekMode = SeekMode::Accurate;
  /**
   * What the running seek was asked for (`requestedUs` of its result): the
   * call's target before the clamp, kept when the player restarts the seek
   * itself (a view attaching, a decoder retry, an eviction).
   */
  int64_t seekRequestedUs = 0;
  /** The running seek's target was clamped to the seekable range (result `clamped`). */
  bool seekClamped = false;
  /**
   * The background paused a playing preview that asked to keep playing,
   * because the app is suspended there: it plays on when the app is back.
   */
  bool resumeOnForeground = false;
  /** It followed the live edge when the background held it: it follows it again when back. */
  bool resumeAtLiveEdge = false;
  /**
   * The platform dropped what the sound output held (iOS: the renderer
   * flushed itself) while the preview did not play: the next start seeks to
   * the position first, which flushes the output and feeds it again.
   */
  bool refeedOnStart = false;
};

struct HandleResult {
  ControllerState state;
  std::vector<PreviewEffect> effects;
  Status status;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
