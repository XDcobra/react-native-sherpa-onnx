#pragma once

#include <memory>

#include "preview/PlaybackClock.h"
#include "preview/Renderers.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

class SampleBufferAudioRenderer : public IAudioRenderer {
 public:
  SampleBufferAudioRenderer();
  ~SampleBufferAudioRenderer() override;
  void* renderer() const { return renderer_; }
  void* synchronizer() const { return synchronizer_; }
  Status Open(int sampleRate, int channels) override;
  void Start() override;
  void Pause() override;
  void Flush(uint64_t gen) override;
  void SetVolume(float v) override;
  int64_t queuedFrames() const override { return queued_; }
  int Write(const float* data, int frames, int64_t ptsUs) override;
  int64_t FramesWritten() override { return written_; }
  bool PlayedOut() override;
  /**
   * Leaves the synchronizer (the player's SynchronizerClock keeps it and the
   * display layer attached to it) and releases the renderer.
   */
  void Close() override;

 private:
  struct ResetHook;
  /** Stops the current renderer's flush observer (the hook no longer calls the owner). */
  void StopWatching();

  void* renderer_ = nullptr;
  /** The observer of the renderer's automatic flush, and what it calls. */
  void* flushObserver_ = nullptr;
  std::shared_ptr<ResetHook> hook_;
  void* synchronizer_ = nullptr;
  const void* formatDesc_ = nullptr;  // CMAudioFormatDescriptionRef
  /** The renderer reported its failure (once). */
  bool failed_ = false;
  int sampleRate_ = 0;
  int channels_ = 0;
  int64_t queued_ = 0;
  int64_t written_ = 0;
  int64_t writtenEndUs_ = 0;  // media time at the end of the last frame written
};

class SynchronizerClock : public IPlaybackClock {
 public:
  /** Retains `synchronizer` (it must outlive the audio renderer that created it). */
  explicit SynchronizerClock(void* synchronizer, bool audioMastered = true);
  ~SynchronizerClock() override;
  SynchronizerClock(const SynchronizerClock&) = delete;
  SynchronizerClock& operator=(const SynchronizerClock&) = delete;

  /**
   * The clock of a preview without audio: a synchronizer with no audio
   * renderer, so the display layer still has a timebase to follow. Without
   * it the layer shows every frame as soon as it is enqueued.
   */
  static std::unique_ptr<SynchronizerClock> CreateStandalone();

  /**
   * Drives `layer` (AVSampleBufferDisplayLayer) from this clock. Replaces a
   * previously attached layer; returns false when there is nothing to attach.
   */
  bool AttachVideoLayer(void* layer);
  /**
   * Takes the attached layer out of the synchronizer. A display layer can
   * belong to one synchronizer at a time: a view that moves to another player
   * calls this on the old player's clock first, or adding the layer to the new
   * one throws.
   */
  void DetachVideoLayer();

  int64_t NowMediaUs() override;
  void SetRate(double rate, int64_t atMediaUs) override;
  bool audioMastered() const override { return audioMastered_; }
  /**
   * The synchronizer keeps time without its audio renderer, and the display
   * layer stays on its timebase: it goes on as the clock of a preview
   * without sound.
   */
  bool ContinueWithoutAudio(double rate, int64_t atMediaUs) override;
  /** Asked for a rate above 0 while the synchronizer's timebase stands still. */
  bool Stalled() override;

 private:
  void* synchronizer_ = nullptr;
  void* attachedVideoRenderer_ = nullptr;  // retained layer renderer (LayerRenderer)
  bool audioMastered_ = true;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
