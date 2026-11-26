#pragma once

#include <cstdint>

#include "preview/Renderers.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * `framesRendered` / `framesDropped` / `avOffsetMs` for a display that
 * presents frames by its own timebase (AVSampleBufferDisplayLayer): the
 * renderer hands a frame over and cannot see when it is shown. A frame
 * handed over after its time is shown late (its lateness is the A/V offset)
 * or, more than a frame late, misses its slot: dropped. Frames in time are
 * shown when they are due (offset 0). The clock is the one the player drains
 * the renderer with; while it does not drain (paused) or stands still
 * (seeking, buffering: a keyframe seek shows a frame before its target)
 * nothing is late.
 */
class LateFrameCounter {
 public:
  /** The player's clock now (each Drain). */
  void OnClock(int64_t clockUs, int64_t nowNs) {
    running_ = clockNs_ >= 0 && clockUs != clockUs_;
    clockUs_ = clockUs;
    clockNs_ = nowNs;
  }
  /** A seek or a flush: the clock is not known until the next Drain. */
  void Reset() {
    clockNs_ = -1;
    running_ = false;
  }

  /** A displayable frame handed over at `nowNs`; false: counted dropped. */
  bool OnFrame(int64_t ptsUs, int64_t frameUs, int64_t nowNs, VideoRenderStats* st) {
    constexpr int64_t kFreshNs = 50'000'000;
    if (running_ && clockNs_ >= 0 && nowNs - clockNs_ < kFreshNs) {
      const int64_t lateUs = clockUs_ - ptsUs;
      if (lateUs > (frameUs > 0 ? frameUs : 33'333)) {
        ++st->dropped;
        return false;
      }
      const double offsetMs = lateUs > 0 ? -static_cast<double>(lateUs) / 1000.0 : 0.0;
      st->avOffsetMsMean = st->avOffsetMsMean * 0.9 + offsetMs * 0.1;
    }
    ++st->rendered;
    return true;
  }

  /** One frame's duration of `track` (33.3 ms when it does not say). */
  static int64_t FrameUs(const VideoTrackInfo& track) {
    if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
      return static_cast<int64_t>(1'000'000LL * track.nominalFps.den / track.nominalFps.num);
    }
    return 33'333;
  }

 private:
  int64_t clockUs_ = 0;
  int64_t clockNs_ = -1;
  /** The clock moved between the last two drains. */
  bool running_ = false;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
