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
 * What `seekTo`, `seekBy`, `stepFrame` and `seekToLiveEdge` resolve with
 * (`VideoPreviewSeekResult`): the same on both platforms.
 */
struct PreviewSeekOutcome {
  /** The controller's answer; not ok: the command was rejected. */
  Status status = Status::Ok();
  const char* result = "completed";
  int64_t requestedUs = 0;
  int64_t actualUs = 0;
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
   * and does not call `done`; otherwise `done` gets the seek result JS gets.
   */
  PreviewSeekOutcome SeekTo(int64_t tUs, SeekMode mode, SeekDone done = {});
  PreviewSeekOutcome SeekBy(int64_t deltaUs, SeekMode mode, SeekDone done = {});
  PreviewSeekOutcome StepFrame(int direction, SeekDone done = {});
  PreviewSeekOutcome SeekToLiveEdge(SeekDone done = {});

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
  /** A live buffer's edge, range and end, handed to the controller (at most every 100 ms). */
  void RefreshLive(int64_t clockUs);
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
  std::shared_ptr<VideoEntry> entry_;
  PreviewPlayerOptions opts_;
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
  int64_t lastEmittedPosMs_ = -1;
#ifdef __ANDROID__
  double refreshHz_ = 60.0;
  ANativeWindow* window_ = nullptr;
  sherpa_onnx::codec::Decision displayDecision_;
  sherpa_onnx::codec::Plan displayPlan_;
  // One switch per preview when the chosen decoder cannot show the stream.
  DisplayFallback displayFallback_;
  // The decoder the preview switched to; a re-attached surface starts there.
  std::string fallbackProvider_;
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
