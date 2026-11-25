#pragma once

#include <atomic>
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
  /** G6: the compositor, the legacy renderers, or the rule (`ResolveRendererMode`). */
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

class PreviewPlayer {
 public:
  PreviewPlayer(std::string id, std::shared_ptr<VideoEntry> entry,
                PreviewPlayerOptions opts);
  ~PreviewPlayer();

  const std::string& id() const { return id_; }
  const ControllerState& state() const { return state_; }
  std::shared_ptr<VideoEntry> entry() const { return entry_; }
  const PreviewPlayerOptions& options() const { return opts_; }

  HandleResult Post(const PreviewInput& input, int64_t nowMediaUs,
                    int64_t nowNs = 0);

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
   * Installs a legacy (not compositor) renderer. `decoder`: the decoder provider
   * it plays with (iOS: the codec plan's choice), shown in
   * `stats.renderer.decoders`; empty when the platform layer decodes unseen.
   */
  void TakeVideoRenderer(std::unique_ptr<IVideoRenderer> r, std::string decoder = {}) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    vfeed_.reset();
    ownedVideo_ = std::move(r);
    video_ = ownedVideo_.get();
    legacyDecoder_ = std::move(decoder);
  }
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
   * G6: installs the legacy renderer on the same view and posts
   * `SurfaceAttached` (Auto hands over to it when the GPU path fails).
   */
  using LegacyFactory = std::function<Status()>;
  /**
   * Installs the compositor as the video renderer (configured; it opens on
   * its own thread), with the factories for its one software switch and the
   * Auto mode's hand-over to the legacy renderer. Posts `SurfaceAttached`.
   */
  Status AttachCompositor(CompositorFactory compositor, LegacyFactory legacy);
  /** The renderer this preview uses for a view now (Compositor or Legacy). */
  RendererMode ResolvedRenderer() const;
  /** E25: the clip is HDR or Log (only the compositor tone maps it). */
  bool HdrOrLogClip() const;
  /** The display's vsync grid, shared with the compositor's presenter. */
  /** The options the compositor gets (owner, policy, timeline, vsync). */
  struct CompositorBase {
    std::string ownerKey;
    sherpa_onnx::codec::Policy policy = sherpa_onnx::codec::Policy::PreferHardware;
    const Timeline* timeline = nullptr;
    std::shared_ptr<VsyncGrid> vsync;
    /** `renderer: auto`: the compositor only on a zero-copy decode path. */
    bool zeroCopyOnly = false;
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
   * (`VIDEO_PREVIEW_INVALID_ARGUMENT` for `renderer: 'legacy'`, a live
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
  float volume() const { return volume_; }
  bool muted() const { return muted_; }

  std::string SnapshotJson() const;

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
  void StartFeeds(const PreviewEffect& e);
  int64_t NowNs() const;
#ifdef __ANDROID__
  std::unique_ptr<IVideoRenderer> MakeSurfaceRenderer(
      const sherpa_onnx::codec::Provider* provider, const VideoTrackInfo& track,
      Status* st);
  void HandleRendererFailure();
  Status AttachSurfaceLegacy();
#endif
  /** A compositor failure: one software switch, the Auto hand-over, or the generic failure. */
  void HandleCompositorFailure();
  void RecordFrameShown();
  std::string RendererJson() const;

  std::string id_;
  std::shared_ptr<VideoEntry> entry_;
  PreviewPlayerOptions opts_;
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
  float volume_ = 1.f;
  bool muted_ = false;
  AudioClockEstimator audioClock_;
  /** Ends the output's stream once the end of the clip's sound is written. */
  AudioDrain audioDrain_;
  /** When the pump began to wait for the output to play out (0: not waiting). */
  int64_t drainWaitSinceNs_ = 0;
  // The pump thread belongs to pumpMu_: EnsurePump starts it, StopPump closes
  // it for good (a stopped player never restarts, so a feed restart racing the
  // release cannot assign over a joinable thread).
  std::mutex pumpMu_;
  bool pumpClosed_ = false;
  std::atomic<bool> pumpRun_{false};
  std::thread pump_;
  mutable std::recursive_mutex mu_;
  double clockRate_ = 0;
  int64_t lastProgressEmitNs_ = 0;
  int64_t lastEmittedPosMs_ = -1;
  // G6: renderer choice and readouts.
  std::shared_ptr<VsyncGrid> vsync_ = std::make_shared<VsyncGrid>();
  CompositorFactory compositorFactory_;
  LegacyFactory legacyFactory_;
  bool compositorSwitched_ = false;
  bool forceLegacy_ = false;
  bool usingCompositor_ = false;
  std::atomic<bool> rendererFailPending_{false};
  /** E23: the last picture size sent as a `videoSize` event (width << 32 | height). */
  std::atomic<int64_t> videoSizeSent_{0};
  Status rendererFail_ = Status::Ok();
  mutable std::mutex shownMu_;
  std::deque<int64_t> shownNs_;
  /** The decoder provider of the legacy renderer in use (`TakeVideoRenderer`). */
  std::string legacyDecoder_;
#ifdef __ANDROID__
  double refreshHz_ = 60.0;
  ANativeWindow* window_ = nullptr;
  sherpa_onnx::codec::Decision displayDecision_;
  sherpa_onnx::codec::Plan displayPlan_;
  // One switch per preview when the chosen decoder cannot show the stream.
  DisplayFallback displayFallback_;
  // The decoder the preview switched to; a re-attached surface starts there.
  std::string fallbackProvider_;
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
  /** The app went to the background: pauses every playing preview that asked for pauseOnBackground (one path for Android and iOS). */
  void NotifyAppBackground();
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
