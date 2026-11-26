#pragma once

#include <atomic>
#include <cstdint>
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
#include "preview/PlaybackClock.h"
#include "preview/PlaybackController.h"
#include "preview/Renderers.h"
#include "preview/VideoFeeder.h"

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
};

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
  const std::vector<PreviewEffect>& lastEffects() const { return lastEffects_; }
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
  void SetClock(std::unique_ptr<IPlaybackClock> clock) {
    clock_ = std::move(clock);
  }
  // Renderer swaps drop the video feeder: it holds a raw pointer to the old
  // renderer, and the next FlushAll (e.g. from SurfaceAttached) would use it
  // after the old renderer was destroyed. StartFeed recreates the feeder with
  // the new renderer. Locked against the pump thread.
  void SetVideoRenderer(IVideoRenderer* r) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    vfeed_.reset();
    video_ = r;
  }
  void SetAudioRenderer(IAudioRenderer* r) { audio_ = r; }
  void TakeAudioRenderer(std::unique_ptr<IAudioRenderer> r) {
    ownedAudio_ = std::move(r);
    audio_ = ownedAudio_.get();
  }
  void TakeVideoRenderer(std::unique_ptr<IVideoRenderer> r) {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    vfeed_.reset();
    ownedVideo_ = std::move(r);
    video_ = ownedVideo_.get();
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

  void SetVolume(float v);
  void SetMuted(bool muted);
  void SetLoop(bool loop);
  /**
   * The platform took the sound away (Android focus loss, iOS session
   * interruption): `audioInterrupted { reason }`, the preview pauses, and the
   * snapshot's audio says `interrupted` until the next play.
   */
  void AudioInterrupted(const std::string& reason);
  float volume() const { return volume_; }
  bool muted() const { return muted_; }
  /** The reason of the last audio interruption since the last play ("" when none). */
  const std::string& audioInterruption() const { return audioInterruption_; }
  /** The code of the failure that took the sound away ("" while it plays). */
  const std::string& audioFailure() const { return audioFailCode_; }
  /** Times the sound output ran dry while playing (`stats.audioUnderruns`). */
  int64_t audioUnderruns() const { return underruns_.load(); }
  /**
   * Fault injection for the host tests and the example app's device checks
   * (not a create option, not in the native module's spec). A device build
   * reaches it only through the `SherpaOnnxPreviewTestFaults` module, which
   * is compiled in with the example's build flag (gradle property
   * `sherpaOnnxTestFaults`, podspec `ENV['SHERPA_ONNX_TEST_FAULTS']`). The
   * sound output reports a failure `afterMs` from now, as a dead AudioTrack
   * does, handled by the pump like a real one.
   */
  void FailAudioOutputAfter(int64_t afterMs);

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
#endif

  std::string id_;
  /** Empty: the host's monotonic clock (SetTimeSource). */
  TimeSource now_;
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
  Status audioFail_ = Status::Ok();
  std::string audioFailCode_;
  /** When the sound output was last flushed (a seek): older timestamps are stale. */
  int64_t audioFlushNs_ = 0;
  /** When the injected output failure is due (0: none; FailAudioOutputAfter). */
  int64_t injectedAudioFailNs_ = 0;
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
  std::vector<PreviewEffect> lastEffects_;
  std::unique_ptr<IPlaybackClock> clock_;
  IVideoRenderer* video_ = nullptr;
  IAudioRenderer* audio_ = nullptr;
  std::unique_ptr<IVideoRenderer> ownedVideo_;
  std::unique_ptr<IAudioRenderer> ownedAudio_;
  std::unique_ptr<VideoFeeder> vfeed_;
  std::unique_ptr<AudioFeeder> afeed_;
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
  int64_t lastLiveRefreshNs_ = 0;
  int64_t lastEmittedPosUs_ = -1;
#ifdef __ANDROID__
  double refreshHz_ = 60.0;
  ANativeWindow* window_ = nullptr;
  std::atomic<bool> rendererFailPending_{false};
  Status rendererFail_ = Status::Ok();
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
