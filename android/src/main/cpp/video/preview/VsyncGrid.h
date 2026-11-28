#pragma once

#include <atomic>
#include <cstdint>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * The display's vsync grid as the platform reports it (Android Choreographer,
 * iOS CADisplayLink): the time of the latest vsync and the period, in the
 * clock the presentation times use (CLOCK_MONOTONIC / host time, ns).
 *
 * The compositor preview presents each frame with a timestamp
 * (`eglPresentationTimeANDROID`, `presentDrawable:atTime:`). A frame due at
 * time `t` belongs on the vsync nearest to `t`; the timestamp it is presented
 * with is half a period before that vsync, so the display takes it on exactly
 * that one and not on the vsync before (a timestamp right at a vsync boundary
 * would land on either, and the picture would judder). MediaCodec's
 * `releaseOutputBufferAtTime` snaps to the vsync the same way; this keeps the
 * compositor's pacing at least as even.
 *
 * Written from the vsync thread, read from the pump thread: lock-free.
 */
class VsyncGrid {
 public:
  /** One vsync. `periodNs` 0 keeps the previous period. */
  void OnVsync(int64_t vsyncNs, int64_t periodNs) {
    if (periodNs > 0) period_.store(periodNs, std::memory_order_relaxed);
    last_.store(vsyncNs, std::memory_order_release);
  }
  /** The period without a vsync callback (the refresh rate the view reports). */
  void SetPeriod(int64_t periodNs) {
    if (periodNs > 0) period_.store(periodNs, std::memory_order_relaxed);
  }

  int64_t periodNs() const { return period_.load(std::memory_order_relaxed); }
  int64_t lastVsyncNs() const { return last_.load(std::memory_order_acquire); }
  bool known() const { return lastVsyncNs() > 0; }

  /** The vsync nearest to `dueNs` (`dueNs` itself before the first vsync). */
  int64_t VsyncNear(int64_t dueNs) const {
    const int64_t last = lastVsyncNs();
    const int64_t p = periodNs();
    if (last <= 0 || p <= 0) return dueNs;
    const int64_t d = dueNs - last;
    // Round to the nearest whole period, also for times before `last`.
    int64_t k = d >= 0 ? (d + p / 2) / p : -((-d + p / 2 - 1) / p);
    return last + k * p;
  }

  /**
   * The timestamp to present a frame due at `dueNs` with: half a period
   * before its vsync. `dueNs` unchanged while no vsync is known.
   */
  int64_t PresentTimeFor(int64_t dueNs) const {
    if (!known() || periodNs() <= 0) return dueNs;
    return VsyncNear(dueNs) - periodNs() / 2;
  }

 private:
  std::atomic<int64_t> last_{0};
  std::atomic<int64_t> period_{16'666'667};
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
