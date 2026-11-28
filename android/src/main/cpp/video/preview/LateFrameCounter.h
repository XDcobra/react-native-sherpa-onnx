#pragma once

#include <cstdint>
#include <functional>
#include <queue>
#include <vector>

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
 * shown when they are due (offset 0): they count as rendered once the clock
 * reaches them, not when they are handed over (the layer takes frames well
 * ahead of its time, a paused preview a whole clip's worth); a flush drops
 * the ones still waiting, unshown. The clock is the one the player drains
 * the renderer with; while it does not drain (paused) or stands still
 * (seeking, buffering: a keyframe seek shows a frame before its target)
 * nothing is late.
 */
class LateFrameCounter {
 public:
  /** The player's clock now (each Drain): the frames it reached were shown. */
  void OnClock(int64_t clockUs, int64_t nowNs, VideoRenderStats* st) {
    running_ = clockNs_ >= 0 && clockUs != clockUs_;
    clockUs_ = clockUs;
    clockNs_ = nowNs;
    while (!waiting_.empty() && waiting_.top() <= clockUs) {
      waiting_.pop();
      ++st->rendered;
    }
  }
  /**
   * The renderer reported the first frame of a seek shown (`ptsUs`, the lowest
   * queued): it counts now. The player does not drain a paused preview, so a
   * seek that ends paused would otherwise never count the frame it shows.
   */
  void OnFirstShown(int64_t ptsUs, VideoRenderStats* st) {
    if (!waiting_.empty() && waiting_.top() == ptsUs) {
      waiting_.pop();
      ++st->rendered;
    }
  }
  /** A seek or a flush: the clock is not known until the next Drain. */
  void Reset() {
    clockNs_ = -1;
    running_ = false;
    waiting_ = {};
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
    if (clockNs_ >= 0 && ptsUs <= clockUs_) {
      ++st->rendered;
    } else {
      waiting_.push(ptsUs);
    }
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
  /** In-time frames handed over whose time has not come yet (earliest first). */
  std::priority_queue<int64_t, std::vector<int64_t>, std::greater<int64_t>> waiting_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
