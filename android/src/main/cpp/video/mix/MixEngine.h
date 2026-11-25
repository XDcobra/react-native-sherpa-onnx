#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "mix/MixRender.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

/**
 * The live side of a mixer: a playhead that renders blocks of the current
 * plan for the audio output.
 *
 * Threads: one control thread (`Publish`, `RequestSeek`, `Collect`) and one
 * render thread (`Render`). They meet only through atomics: a published plan
 * is taken at the next block boundary, and the old one is handed back to the
 * control thread to be freed, so the render thread never blocks, allocates
 * or frees. A swap while playing crossfades the two plans over `swapFrames`
 * frames so a change never clicks.
 */
class MixEngine {
 public:
  MixEngine(int sampleRate, int channels);
  ~MixEngine();
  MixEngine(const MixEngine&) = delete;
  MixEngine& operator=(const MixEngine&) = delete;

  int sampleRate() const { return rate_; }
  int channels() const { return channels_; }
  /** Frames of the old-to-new crossfade after a swap (10 ms). */
  int swapFrames() const { return swapFrames_; }
  /** The largest `count` a `Render` call takes. */
  static constexpr int kMaxBlock = 4096;

  /** Control thread. The first plan takes effect at once. */
  void Publish(CompiledPtr plan);
  /** Control thread: the next block starts at `frame`. */
  void RequestSeek(int64_t frame);
  /** Control thread: frees plans the render thread is done with. */
  void Collect();

  /**
   * Render thread: `count` (<= kMaxBlock) frames from the playhead into `out`
   * (interleaved); returns the frame the block starts at.
   */
  int64_t Render(float* out, int count);

  /** A published plan the render thread has not taken yet (any thread). */
  bool hasPendingPlan() const { return pending_.load(std::memory_order_acquire) != nullptr; }

  /** Frame the next `Render` starts at (any thread). */
  int64_t cursor() const { return cursor_.load(std::memory_order_acquire); }
  /** Frames of the plan in use (any thread). */
  int64_t frames() const { return frames_.load(std::memory_order_acquire); }
  /** Plans taken over by the render thread so far. */
  uint64_t swaps() const { return swaps_.load(std::memory_order_relaxed); }

 private:
  struct Slot {
    CompiledPtr plan;
  };
  static constexpr int kRetired = 16;

  void Retire(Slot* s);

  const int rate_;
  const int channels_;
  const int swapFrames_;
  // Render-thread state.
  Slot* current_ = nullptr;
  Slot* fadeFrom_ = nullptr;
  int fadeDone_ = 0;
  std::vector<float> scratch_;
  std::vector<Slot*> overflow_;
  // Shared.
  std::atomic<Slot*> pending_{nullptr};
  std::atomic<Slot*> retired_[kRetired];
  std::atomic<int64_t> seek_{-1};
  std::atomic<int64_t> cursor_{0};
  std::atomic<int64_t> frames_{0};
  std::atomic<uint64_t> swaps_{0};
};

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
