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
  void Close() override;
  /**
   * Drives `layer` (AVSampleBufferDisplayLayer) from this audio clock. Without
   * it the layer has no timebase and shows every frame as soon as it is
   * decoded (video races ahead, then freezes while the clock keeps running).
   * Replaces a previously attached layer.
   */
  void AttachVideoLayer(void* layer);

 private:
  void* renderer_ = nullptr;
  void* synchronizer_ = nullptr;
  void* attachedVideoRenderer_ = nullptr;  // retained sampleBufferRenderer
  const void* formatDesc_ = nullptr;  // CMAudioFormatDescriptionRef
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

  int64_t NowMediaUs() override;
  void SetRate(double rate, int64_t atMediaUs) override;
  bool audioMastered() const override { return audioMastered_; }

 private:
  void* synchronizer_ = nullptr;
  void* attachedVideoRenderer_ = nullptr;  // retained sampleBufferRenderer
  bool audioMastered_ = true;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
