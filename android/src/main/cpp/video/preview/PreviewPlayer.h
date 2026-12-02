#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "VideoEntry.h"
#include "live/LiveVideoEntry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecTypes.h"
#include "decode/DecoderPool.h"
#include "preview/AudioDrain.h"
#include "preview/AudioFeeder.h"
#include "preview/DisplayDecoderChoice.h"
#include "preview/PreviewComposition.h"
#include "preview/PlaybackClock.h"
#include "preview/PlaybackController.h"
#include "preview/Renderers.h"
#include "preview/PreviewDynamicRange.h"
#include "preview/RendererChoice.h"
#include "preview/VideoFeeder.h"
#include "preview/VsyncGrid.h"

#ifdef __ANDROID__
struct ANativeWindow;
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

struct PreviewPlayerOptions {
  ControllerConfig controller;
  AudioDecision audioDecision = AudioDecision::Track;
  std::string codecName;
  std::optional<sherpa_onnx::codec::Policy> decodePolicy;
  float volume = 1.f;
  bool muted = false;
  int progressIntervalMs = 250;
  /** G6: the compositor, the platform renderers, or the rule (`ResolveRendererMode`). */
  RendererMode renderer = RendererMode::Auto;
  /**
   * E23: the canvas, fit and crop of the preview's picture, a
   * `compose::FramingWire` with one piece (the clip). Empty = the clip as
   * it is. A framed preview needs the compositor (`Auto` resolves to it).
   */
  compose::FramingWire framing;
  /**
   * E26: texts burned into the preview, as the JSON array `ParseTexts` reads
   * (empty = none), timed on the clip's own timeline (0 = its first frame).
   * Only the compositor draws them: `Auto` then resolves to the compositor.
   */
  std::string textsJson;
  /**
   * E25 `dynamicRange: 'keepHdr'`: an HDR / Log clip is shown as HDR where
   * the display and the presenter can (`ResolvePreviewDynamicRange`); else,
   * and by default, the export's SDR picture.
   */
  bool keepHdr = false;
};

/**
 * E23: the canvas of the preview options checked as the export checks it
 * (`ParseFraming`'s length and colour, `ValidateCanvas`'s ranges), so a bad
 * `canvas.background.color` fails the create instead of drawing black.
 */
inline Status ValidatePreviewFraming(const compose::FramingWire& framing) {
  if (framing.empty()) return Status::Ok();
  compose::FramingSpec spec;
  Status st = compose::ParseFraming(framing, 1, &spec);
  if (!st.ok) return st;
  return compose::ValidateCanvas(spec.canvas);
}

class CompositorRenderer;
}  // namespace preview
namespace mix {
class AudioMixer;
}  // namespace mix
namespace preview {

/**
 * Makes and configures the view's renderer for `track` on the decoder
 * `provider`, a step of the preview's display plan (null: the platform's
 * default decoder, for a stream the catalog has no row for); null with `*st`
 * when it cannot. The player walks the plan and holds the step's slot.
 */
using VideoRendererFactory = std::function<std::unique_ptr<IVideoRenderer>(
    const sherpa_onnx::codec::Provider* provider, const VideoTrackInfo& track,
    Status* st)>;

/**
 * What `seekTo`, `seekBy`, `stepFrame` and `seekToLiveEdge` resolve with
 * (`VideoPreviewSeekResult`): the same on both platforms.
 */
struct PreviewSeekOutcome {
  /** The controller's answer; not ok: the command was rejected. */
  Status status = Status::Ok();
  /** `completed`, `clamped` (the target was outside the seekable range) or `superseded`. */
  const char* result = "completed";
  /** What the command asked for (seekBy: the position plus the delta; seekToLiveEdge: the edge). */
  int64_t requestedUs = 0;
  /** Where it went: the frame shown (superseded: where the newer seek goes). */
  int64_t actualUs = 0;
  /** The seek ended (its frame is shown, or a newer seek replaced it). */
  bool settled = true;
};

/** Settles one seek command: called once with its result (or its rejection). */
using SeekDone = std::function<void(const PreviewSeekOutcome&)>;

class PreviewPlayer {
 public:
  PreviewPlayer(std::string id, std::shared_ptr<VideoEntry> entry,
                PreviewPlayerOptions opts);
  ~PreviewPlayer();

  const std::string& id() const { return id_; }
  const ControllerState& state() const { return state_; }
  /** How long the pump sleeps after its last round, µs. */
  int64_t pumpIntervalUs() const { return pumpIntervalUs_.load(std::memory_order_relaxed); }
  std::shared_ptr<VideoEntry> entry() const { return entry_; }
  const PreviewPlayerOptions& options() const { return opts_; }

  HandleResult Post(const PreviewInput& input, int64_t nowMediaUs,
                    int64_t nowNs = 0);

  /**
   * Seek commands of the bridges. A rejected command returns a failed status
   * and does not call `done`. Otherwise `done` is called once, when the seek
   * ends: its frame is shown (`completed` / `clamped`), a newer seek command
   * replaced it (`superseded`), or the player was released or failed (a failed
   * status). Without a view that is at once (the returned outcome is settled
   * then); with one it is on the thread that shows the frame. A seek the player
   * starts itself meanwhile (a view attaching, a decoder retry, an eviction)
   * does not end it.
   */
  PreviewSeekOutcome SeekTo(int64_t tUs, SeekMode mode, SeekDone done = {});
  PreviewSeekOutcome SeekBy(int64_t deltaUs, SeekMode mode, SeekDone done = {});
  PreviewSeekOutcome StepFrame(int direction, SeekDone done = {});
  PreviewSeekOutcome SeekToLiveEdge(SeekDone done = {});

  /**
   * Where the player reads the time: its pump, its live checks and the
   * monotonic clocks it makes (the default one, and the one that takes over
   * when the sound fails). The host's monotonic clock unless set; set it
   * before Prepare (it replaces the clock with a monotonic one on `now`).
   */
  void SetTimeSource(TimeSource now);
  /**
   * Replaces the clock (iOS: the audio output's synchronizer, opened after
   * `SetComposition`). Under the player's lock: the pump reads the clock; the
   * new one goes on at the position and rate of the old one.
   */
  void SetClock(std::unique_ptr<IPlaybackClock> clock);
  /** Locked against the pump; drops the audio feeder, which writes to the old output. */
  void SetAudioRenderer(IAudioRenderer* r);
  /**
   * Plays `provider` (a mixer) as the preview's sound instead of the clip's
   * track; nullptr gives the track back. Restarts the feeds at the current
   * position. `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` when the preview has no audio
   * output (a clip without a playable audio track).
   */
  Status SetAudioProvider(std::shared_ptr<IPcmProvider> provider);
  bool hasAudioProvider() const { return audioProvider_ != nullptr; }
  std::shared_ptr<IPcmProvider> audioProvider() const { return audioProvider_; }
  /** As `SetAudioRenderer`, owning the output. */
  void TakeAudioRenderer(std::unique_ptr<IAudioRenderer> r);
  /**
   * Installs a platform (not compositor) renderer. `decoder`: the decoder provider
   * it plays with (iOS: the codec plan's choice), shown in
   * `stats.renderer.decoders`; empty when the platform layer decodes unseen.
   */
  void TakeVideoRenderer(std::unique_ptr<IVideoRenderer> r, std::string decoder = {}) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    vfeed_.reset();
    ownedVideo_ = std::move(r);
    video_ = ownedVideo_.get();
    platformDecoder_ = std::move(decoder);
  }
  /**
   * A view attached: its renderer is made by `make` on the display plan
   * (MakeOnDisplayPlan) and the preview seeks to show its frame. A live
   * buffer without its codec config yet (the view attached before the
   * producer's first packets) keeps `make` until the config arrives and makes
   * the renderer then, on the pump thread; a detach, a release or a buffer
   * that finishes without a config ends the wait. When every decoder of the
   * plan is taken the result is VIDEO_PREVIEW_DECODER_BUSY: the view keeps
   * waiting (`videoAttached` false), the pump tries again every 250 ms and
   * takes a decoder when one is released, and play() rejects with the code
   * until then (it tries once more first). A preview without a view plays
   * its sound without a display slot.
   */
  Status AttachVideo(VideoRendererFactory make);
  /** A view waits for the live buffer's codec config. */
  bool videoWaitsForConfig() const;
  /** A view waits for a display decoder: every one its plan allows is taken. */
  bool videoWaitsForDecoder() const;
  /**
   * The view's surface/layer is going away (unmount, off screen, other
   * player). Renderers draw into it without owning it, so the renderer and
   * the feeder that points at it are dropped before the surface dies; the pump
   * thread kept calling into a freed display layer otherwise.
   */
  void DetachVideoRenderer();
  /** Takes over the arbiter lease of the display decoder (AttachSurface). */
  void SetDisplayLease(sherpa_onnx::codec::Lease lease);
  bool HoldsDisplayLease() const;
  IPlaybackClock* clock() { return clock_.get(); }
  IAudioRenderer* audioRenderer() { return audio_; }

  void ExecuteEffects(const std::vector<PreviewEffect>& fx);

  /**
   * G6: makes a compositor renderer for this preview (`softwareOnly` after a
   * decoder failure), presenting through the platform's view. Set by the
   * platform when it attaches a view in compositor mode.
   */
  using CompositorFactory = std::function<std::unique_ptr<IVideoRenderer>(bool softwareOnly)>;
  /**
   * G6: installs the platform renderer on the same view and posts
   * `SurfaceAttached` (Auto hands over to it when the GPU path fails).
   */
  using PlatformFactory = std::function<Status()>;
  /**
   * Installs the compositor as the video renderer (configured; it opens on
   * its own thread), with the factories for its one software switch and the
   * Auto mode's hand-over to the platform renderer. Posts `SurfaceAttached`.
   */
  Status AttachCompositor(CompositorFactory compositor, PlatformFactory platform);
  /** The renderer this preview uses for a view now (Compositor or Platform). */
  RendererMode ResolvedRenderer() const;
  /** A framed picture, texts, an HDR / Log clip, keepHdr or a clip the platform renderer cannot mirror: what `Auto` keeps on the compositor. */
  bool CompositorOnlyFeature() const;
  /** E25: the clip is HDR or Log (only the compositor tone maps it). */
  bool HdrOrLogClip() const;
  /** The display's vsync grid, shared with the compositor's presenter. */
  /** The options the compositor gets (owner, policy, timeline, vsync). */
  struct CompositorBase {
    std::string ownerKey;
    sherpa_onnx::codec::Policy policy = sherpa_onnx::codec::Policy::PreferHardware;
    const Timeline* timeline = nullptr;
    std::shared_ptr<VsyncGrid> vsync;
    /** E23: see `PreviewPlayerOptions::framing`. */
    compose::FramingWire framing;
    /**
     * E5: the composition to play (read at every renderer made, so a software
     * switch after an update gets the current one); null for a clip preview.
     */
    std::function<std::shared_ptr<const PreviewCompositionSpec>()> composition;
    std::shared_ptr<VideoEntry> entry;
    /** E26 texts (JSON), drawn by the compositor. */
    std::string textsJson;
    /** E25: the composition's output (SDR, or HDR on an HDR display) and the surface's transfer. */
    compose::OutputRequest outputRequest;
    int surfaceTransfer = 1;
    std::string dynamicRangeReason;
  };
  CompositorBase compositorBase() const;
  /** E25: what this preview shows (SDR or HDR) and why. */
  PreviewRangeDecision DynamicRange() const;
  /**
   * E23: the size of the picture the preview shows (the canvas: the clip's
   * upright size, or the framing's canvas), known before a view attached.
   * False for a clip without a video track yet.
   */
  bool VideoSize(int* width, int* height) const;
  /**
   * G6 `captureFrame`: the compositor's last presented canvas into a new
   * offline image buffer, compared with `compareTo` (an image buffer id) when
   * given. JSON `{ imageBufferId, width, height, sourcePtsUs,
   * sourceFrameIndex, outputPtsUs, psnrDb?, maxError?, meanError? }` or
   * `{ errorCode, message }`. Waits for the render thread without the
   * player's lock (the pump goes on).
   */
  std::string CaptureFrameJson(const std::string& compareTo);

  /**
   * E5: the preview shows a composition (`exportVideo`'s segments, blanks and
   * overlays) instead of the clip, on the output timeline: position, seeks,
   * steps, loop and the end are in output time, and the sound is the clip's
   * track cut like the picture (`CompositionAudio::Track`), nothing, or a
   * mixer attached with `SetAudioProvider`. Called again it updates the
   * composition in place: a change of the overlays does not touch the feeds; a
   * change of the frames restarts the video feed at the same output time (the
   * sound is swapped live, never flushed). Needs the compositor renderer
   * (`VIDEO_PREVIEW_INVALID_ARGUMENT` for `renderer: 'platform'`, a live
   * buffer, or an unusable range).
   *
   * Nothing is taken before the view's compositor took the new composition
   * (X-1): an update while it still opens waits for the open, one it refuses
   * (`VIDEO_PREVIEW_INVALID_STATE` after a failed open) changes nothing. The
   * composition is loaded, its images decoded and its timing and sound
   * planned without the player's lock, and the render thread is waited for
   * without it (X-2): the pump keeps feeding the sound and the picture.
   */
  Status SetComposition(std::shared_ptr<const PreviewCompositionSpec> spec);
  std::shared_ptr<const PreviewCompositionSpec> composition() const;
  /** The composition's length on the output timeline (0: none). */
  int64_t compositionDurationUs() const;
  /**
   * What the platform needs to open the preview's audio output after
   * `SetComposition`: true with the format when the sound plays.
   */
  bool CompositionAudioFormat(int* sampleRate, int* channels) const;
  /** A/V sync readouts of the last second of playback (JSON object); `{}` before a frame was shown. */
  std::string SyncJson() const;

  void SetVolume(float v);
  void SetMuted(bool muted);
  void SetLoop(bool loop);
  /**
   * The platform took the sound away (Android focus loss, iOS session
   * interruption): `audioInterrupted { reason }`, the preview pauses, and the
   * snapshot's audio says `interrupted` until the next play.
   */
  void AudioInterrupted(const std::string& reason);
  /**
   * The app went to the background (`suspends`: it is suspended there, iOS
   * without the `audio` background mode) or came back to the foreground.
   */
  void AppLifecycle(bool background, bool suspends);
  /**
   * Whether the preview plays sound the viewer can hear: a sound output
   * exists (a clip without audio, or a failed output, has none), not muted,
   * volume above 0.
   */
  bool AudiblePlayback() const;
  /**
   * `fn(audible)` runs now and whenever `AudiblePlayback()` changes (on any
   * thread; it must not block). iOS: the display layer keeps the screen awake
   * only while the preview is audible. `nullptr` removes it.
   */
  void SetAudibleListener(std::function<void(bool)> fn);
  float volume() const { return volume_; }
  bool muted() const { return muted_; }
  /** The reason of the last audio interruption since the last play ("" when none). */
  const std::string& audioInterruption() const { return audioInterruption_; }
  /** The code of the failure that took the sound away ("" while it plays). */
  const std::string& audioFailure() const { return audioFailCode_; }
  /** Times the sound output ran dry while playing (`stats.audioUnderruns`). */
  int64_t audioUnderruns() const { return underruns_.load(); }

  std::string SnapshotJson() const;
  /**
   * Frames shown on the view's surface since it was last attached. The
   * Android SurfaceView keeps its window region closed until this is above 0,
   * so a new surface shows what lies under the view instead of an empty hole.
   */
  int64_t framesSinceAttach() const { return framesSinceAttach_.load(); }

#ifdef __ANDROID__
  Status AttachSurface(ANativeWindow* window, double refreshHz);
  void DetachSurface();
  void SetRefreshHz(double hz);
#endif

  void PumpOnce();
  void EnsurePump();
  void StopPump();

 private:
  void Emit(const std::string& type, const std::string& json);
  void EmitProgress(bool force);
  /** A live buffer's edge, range and end, handed to the controller (at most every 100 ms). */
  void RefreshLive(int64_t clockUs);
  /**
   * Each pump, for a live buffer: the clock reached the newest frame of a
   * recording buffer (`DataStarved`, held there), enough arrived again
   * (`DataAvailable`), or the ring dropped the data under the playhead
   * (`Evicted`).
   */
  void CheckLiveData(int64_t clockUs);
  /**
   * Makes the view's renderer for the buffer's track and attaches it; when
   * every display decoder is taken the view waits for one (`videoBusy_`).
   */
  Status MakeVideoRenderer(const VideoRendererFactory& make);
  /**
   * No decoder can show the clip for the decode policy (the view's renderer
   * did not open, or the compositor's hardware decoder produced no picture
   * under `hardware`): the preview ends in `error` with the status's code, and
   * play() rejects with it. Only for a status that retrying does not change.
   */
  void ReportVideoUnavailable(const Status& st);
  static bool IsDecoderUnavailable(const Status& st);
  /** The display decode policy in force (create option, else the clip's, else the global one). */
  sherpa_onnx::codec::Policy DisplayPolicy() const;
  /**
   * The view's renderer on the display plan for `track`: each step in turn
   * (the decoder the preview switched to first), each on its slot in the
   * codec arbiter, whose lease the player then holds. A step whose slot is
   * full is skipped; when no step could be used and one of them was full the
   * result is VIDEO_PREVIEW_DECODER_BUSY (with the holders). No plan: the
   * platform's default decoder, without a slot.
   */
  std::unique_ptr<IVideoRenderer> MakeOnDisplayPlan(const VideoTrackInfo& track,
                                                    const VideoRendererFactory& make,
                                                    Status* st);
  /**
   * A waiting view: its renderer once the codec config arrived or a display
   * decoder may be free again (every 250 ms), or the end of the wait.
   */
  void AttachWaitingVideo();
  /**
   * The sound output reported a failure (inside a write, on the feeder's
   * stack): handled here, after the feeders returned, because it closes the
   * output and drops the audio feeder.
   */
  void HandleAudioFailure();
  /** The platform dropped what the sound output held (handled by the next pump). */
  void HandleOutputReset();
  /**
   * The output's timestamp (frame presented, its host time), when it is one of
   * the sound written since the last flush; false otherwise (the clock then
   * reads the output's head position, which a flush resets).
   */
  bool OutputTimestamp(int64_t* framePosition, int64_t* nanoTime);
  /** Counts the times the output ran dry while playing; polls the output's own count. */
  void TrackUnderruns();
  /** The buffer's track now (a live buffer's is set by its producer). */
  VideoTrackInfo TrackNow() const;
  /** Runs one seek command: its completion is taken by the seek it starts. */
  PreviewSeekOutcome RunSeek(const PreviewInput& in, SeekDone done);
  /** Ends the running seek command (and one not yet started) with a failure. */
  void FailSeeks(const Status& st);
  void StartFeeds(const PreviewEffect& e);
  /** The neighbouring frame's pts in `direction`; false when there is none. */
  bool StepTarget(int direction, int64_t fromUs, int64_t* targetUs) const;
  int64_t NowNs() const;
#ifdef __ANDROID__
  std::unique_ptr<IVideoRenderer> MakeSurfaceRenderer(
      const sherpa_onnx::codec::Provider* provider, const VideoTrackInfo& track,
      Status* st);
  void HandleRendererFailure();
  Status AttachSurfacePlatform();
#endif
  /**
   * A compositor failure: one software switch, the Auto hand-over (to a platform
   * renderer that may wait for a display decoder: the view is then detached),
   * or the generic failure.
   */
  void HandleCompositorFailure();
  /** The view went (or waits for a decoder): a running seek ends at its target. */
  void SettleSeekWithoutView();
  void RecordFrameShown();
  std::string RendererJson() const;

  std::string id_;
  /** Empty: the host's monotonic clock (SetTimeSource). */
  TimeSource now_;
  /** When the feed of the running seek reached the end of the stream (0: not yet). */
  int64_t seekFeedEndedNs_ = 0;
  /** A seek that shows no frame this long after the end of the stream ends where it was going. */
  static constexpr int64_t kSeekNoFrameAfterEosNs = 1'000'000'000;
  std::shared_ptr<VideoEntry> entry_;
  /** `entry_` when it is a live buffer (its edge and range are read each pump). */
  std::shared_ptr<LiveVideoEntry> live_;
  PreviewPlayerOptions opts_;
  /** The completion of the seek command being posted (taken by its StartFeed). */
  SeekDone incomingSeek_;
  /** The completion of the running seek command. */
  SeekDone pendingSeek_;
  std::string audioInterruption_;
  /** The view waiting for the live buffer's codec config or a display decoder (AttachVideo). */
  VideoRendererFactory pendingVideo_;
  /** Not ok while the waiting view's decoders are all taken (VIDEO_PREVIEW_DECODER_BUSY). */
  Status videoBusy_ = Status::Ok();
  /** Not ok once no decoder can show the clip for the policy (see ReportVideoUnavailable). */
  Status videoUnavailable_ = Status::Ok();
  /** When the waiting view last tried for a decoder. */
  int64_t lastBusyTryNs_ = 0;
  sherpa_onnx::codec::Decision displayDecision_;
  sherpa_onnx::codec::Plan displayPlan_;
  // One switch per preview when the chosen decoder cannot show the stream
  // (Android).
  DisplayFallback displayFallback_;
  // The decoder the preview switched to; a re-attached view starts there.
  std::string fallbackProvider_;
  /** A failure of the sound output, handled by the next pump (HandleAudioFailure). */
  std::atomic<bool> audioFailPending_{false};
  /** The sound output dropped what it held (iOS: the renderer flushed itself). */
  std::atomic<bool> outputResetPending_{false};
  int64_t lastOutputResetNs_ = 0;
  Status audioFail_ = Status::Ok();
  std::string audioFailCode_;
  /** When the sound output was last flushed (a seek): older timestamps are stale. */
  int64_t audioFlushNs_ = 0;
  /** stats.audioUnderruns. */
  std::atomic<int64_t> underruns_{0};
  /** Episodes counted by the player for an output without a count of its own. */
  int64_t countedUnderruns_ = 0;
  /** The output's own count when it was closed (it is gone after a failure). */
  int64_t ownUnderrunsBase_ = 0;
  bool starved_ = false;
  int64_t starvedWritten_ = 0;
  /** Since when the output has played everything written (0: it has not), and how much that was. */
  int64_t drySinceNs_ = 0;
  int64_t dryWritten_ = 0;
  int64_t lastUnderrunPollNs_ = 0;
  bool outputCounts_ = false;
  ControllerState state_;
  std::unique_ptr<IPlaybackClock> clock_;
  IVideoRenderer* video_ = nullptr;
  IAudioRenderer* audio_ = nullptr;
  /**
   * Shared: `SetComposition` and `CaptureFrameJson` wait for the compositor
   * without the player's lock, and a view that goes meanwhile closes it (a
   * closed compositor answers at once) without destroying it under them.
   */
  std::shared_ptr<IVideoRenderer> ownedVideo_;
  std::unique_ptr<IAudioRenderer> ownedAudio_;
  std::unique_ptr<VideoFeeder> vfeed_;
  std::unique_ptr<AudioFeeder> afeed_;
  std::shared_ptr<IPcmProvider> audioProvider_;
  // E5 composition state (mu_).
  std::shared_ptr<const PreviewCompositionSpec> composition_;
  std::shared_ptr<const compose::Composition> timing_;
  /** The clip's track cut like the picture, as a mixer (CompositionAudio::Track). */
  std::shared_ptr<mix::AudioMixer> trackMixer_;
  /** The sound of a composition, planned without the player's lock (X-2). */
  struct CompositionAudioPlan;
  /** Plans the sound of `spec` (no lock); makes the mixer of the clip's cut track when none plays yet. */
  Status PrepareCompositionAudio(const PreviewCompositionSpec& spec,
                                 const compose::Composition& timing, bool haveMixer,
                                 CompositionAudioPlan* out) const;
  /** Takes a planned sound (the player's lock; a running mixer was updated before). */
  void CommitCompositionAudioLocked(CompositionAudioPlan& plan);
  Status ApplyCompositionAudioLocked();
  /** One `SetComposition` (or a sound change of it) at a time; taken before `mu_`. */
  std::mutex compositionMu_;
  void RecordPresented(int64_t ptsUs, int64_t presentAtNs);
  int AudioRate() const;
  /**
   * S1: for every frame handed to the display, the audio output's own
   * timestamps give the content heard at the frame's present time; the
   * difference to the frame's content time is the A/V offset (+ = audio
   * ahead). A window of the last second, the whole run, and a slope fitted to
   * one mean per 5 s (the drift). Only while the sound plays: not after its end.
   */
  struct SyncStats {
    struct Sample {
      int64_t atNs = 0;
      double offsetUs = 0;
    };
    std::deque<Sample> window;
    int64_t count = 0;
    double sumUs = 0;
    double maxAbsUs = 0;
    int64_t firstNs = 0;
    /** Frames before this host time (ns) are not measured (a start or seek just happened). */
    int64_t holdoffNs = 0;
    int64_t bucketStartNs = 0;
    double bucketSum = 0;
    int bucketN = 0;
    /** (seconds since the first frame, mean offset ms) per 5 s. */
    std::vector<std::pair<double, double>> trend;
  };
  SyncStats sync_;
  DecoderSlot displaySlot_;
  // The arbiter lease of the display decoder; it lives exactly as long as a
  // renderer holds that decoder (released on detach, taken again on attach).
  sherpa_onnx::codec::Lease displayLease_;
  std::atomic<uint64_t> gen_{0};
  std::atomic<bool> desiredLoop_{false};
  void NotifyAudible();
  std::mutex audibleMu_;
  std::function<void(bool)> audibleListener_;
  int audibleSent_ = -1;
  float volume_ = 1.f;
  bool muted_ = false;
  AudioClockEstimator audioClock_;
  /** Ends the output's stream once the end of the clip's sound is written. */
  AudioDrain audioDrain_;
  /**
   * Looping with a continuous sound output: the feeder wrapped to the start of the
   * sound (`wrapFrame_`: the output's frame where the next run starts); the picture
   * restarts when the output reaches it, and the output is not stopped or flushed.
   */
  bool wrapActive_ = false;
  int64_t wrapFrame_ = 0;
  /** The loop restart ran through the output: the clock's next segment starts at `wrapMapFrame_`. */
  bool wrapMap_ = false;
  int64_t wrapMapFrame_ = 0;
  /** When the pump began to wait for the output to play out (0: not waiting). */
  int64_t drainWaitSinceNs_ = 0;
  // The pump thread belongs to pumpMu_: EnsurePump starts it, StopPump closes
  // it for good (a stopped player never restarts, so a feed restart racing the
  // release cannot assign over a joinable thread).
  std::mutex pumpMu_;
  bool pumpClosed_ = false;
  std::atomic<bool> pumpRun_{false};
  std::thread pump_;
  /**
   * The pump's pace: how long it sleeps after a round (set by PumpOnce), and
   * the wake-up a command posts so its work does not wait for that sleep.
   */
  std::atomic<int64_t> pumpIntervalUs_{5000};
  std::mutex pumpWakeMu_;
  std::condition_variable pumpWakeCv_;
  bool pumpWake_ = false;
  void WakePump();
  /** The pause after this round: short while something is in motion, longer while video only plays or holds. */
  int64_t NextPumpIntervalUs(int fed) const;
  mutable std::recursive_mutex mu_;
  double clockRate_ = 0;
  int64_t lastProgressEmitNs_ = 0;
  int64_t lastLiveRefreshNs_ = 0;
  int64_t lastEmittedPosUs_ = -1;
  // G6: renderer choice and readouts.
  std::shared_ptr<VsyncGrid> vsync_ = std::make_shared<VsyncGrid>();
  CompositorFactory compositorFactory_;
  PlatformFactory platformFactory_;
  bool compositorSwitched_ = false;
  bool forcePlatform_ = false;
  bool usingCompositor_ = false;
  std::atomic<bool> rendererFailPending_{false};
  /** E23: the last picture size sent as a `videoSizeChanged` event (width << 32 | height). */
  std::atomic<int64_t> videoSizeSent_{0};
  Status rendererFail_ = Status::Ok();
  std::atomic<int64_t> framesSinceAttach_{0};
  mutable std::mutex shownMu_;
  std::deque<int64_t> shownNs_;
  /** The decoder provider of the platform renderer in use (`TakeVideoRenderer`). */
  std::string platformDecoder_;
#ifdef __ANDROID__
  double refreshHz_ = 60.0;
  ANativeWindow* window_ = nullptr;
#endif
};

class PreviewRegistry {
 public:
  using EventFn = std::function<void(const std::string& type,
                                     const std::string& playerId,
                                     const std::string& json)>;
  static PreviewRegistry& Instance();
  std::shared_ptr<PreviewPlayer> Create(std::shared_ptr<VideoEntry> entry,
                                        PreviewPlayerOptions opts);
  std::shared_ptr<PreviewPlayer> Get(const std::string& id);
  bool Release(const std::string& id);
  std::vector<std::string> Ids();
  /**
   * The app went to the background: every playing preview that asked for
   * pauseOnBackground pauses (one path for Android and iOS). `suspends`: the
   * app is suspended there (iOS without the `audio` background mode), so the
   * others hold too and play on at NotifyAppForeground.
   */
  void NotifyAppBackground(bool suspends = false);
  /** The app is in the foreground again (iOS): see PreviewPlayer::AppLifecycle. */
  void NotifyAppForeground();
  /** The platform interrupted the sound (iOS session interruption): every preview with audio. */
  void NotifyAudioInterrupted(const std::string& reason);
  void SetEventSink(EventFn fn);
  void Emit(const std::string& type, const std::string& playerId,
            const std::string& json);

 private:
  std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<PreviewPlayer>> map_;
  EventFn events_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
