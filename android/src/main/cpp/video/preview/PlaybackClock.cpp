#include "preview/PlaybackClock.h"

#include <algorithm>
#include <ctime>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

int64_t HostMonotonicNs() {
#if defined(__APPLE__)
  static mach_timebase_info_data_t tb;
  static bool init = false;
  if (!init) {
    mach_timebase_info(&tb);
    init = true;
  }
  return static_cast<int64_t>(mach_absolute_time() * tb.numer / tb.denom);
#else
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
#endif
}

int64_t MonotonicClock::NowNs() const {
  if (nowNsOverride_ >= 0) {
    return nowNsOverride_;
  }
  return now_ ? now_() : HostMonotonicNs();
}

int64_t MonotonicClock::NowMediaUs() {
  if (rate_ <= 0) {
    return anchorMediaUs_;
  }
  const int64_t now = NowNs();
  const int64_t deltaUs = (now - anchorNs_) / 1000;
  return anchorMediaUs_ + static_cast<int64_t>(deltaUs * rate_);
}

void MonotonicClock::SetRate(double rate, int64_t atMediaUs) {
  anchorNs_ = NowNs();
  anchorMediaUs_ = atMediaUs;
  rate_ = rate;
}

void AudioClockEstimator::ResetSegment(int64_t ptsUs, int64_t writtenAtStart,
                                       int64_t nowNs) {
  anchorPtsUs = ptsUs;
  anchorFrame = writtenAtStart;
  framesWritten = writtenAtStart;
  tsFrame = -1;
  tsNanoTime = 0;
  haveTs = false;
  lastMediaUs = ptsUs;
  playPtsUs = ptsUs;
  playHeadFrame = writtenAtStart;
  playNs = nowNs;
  guardNs = nowNs;
  lastSource = nowNs >= 0 ? "play" : "head";
}

void AudioClockEstimator::OnTimestamp(int64_t framePosition, int64_t nanoTime) {
  tsFrame = framePosition;
  tsNanoTime = nanoTime;
  haveTs = true;
}

void AudioClockEstimator::OnHead(int64_t playbackHeadFrames) {
  if (!haveTs) {
    tsFrame = playbackHeadFrames;
  }
}

int64_t AudioClockEstimator::Media(int64_t nowNs, int64_t* correctionUs) const {
  if (sampleRate <= 0 || rate <= 0) {
    lastSource = "paused";
    return lastMediaUs;
  }
  int64_t frame = haveTs ? tsFrame : (tsFrame >= 0 ? tsFrame : anchorFrame);
  if (frame < anchorFrame) {
    frame = anchorFrame;
  }
  if (frame > framesWritten) {
    frame = framesWritten;
  }
  int64_t deviceUs = anchorPtsUs +
                     ((frame - anchorFrame) * 1000000LL) / sampleRate;
  const char* deviceSrc = "head";
  if (haveTs && rate > 0) {
    deviceUs += (nowNs - tsNanoTime) / 1000;
    deviceSrc = "ts";
  } else if (tsFrame < 0) {
    deviceSrc = "play";
  }
  int64_t media = deviceUs;
  lastSource = deviceSrc;
  // The output's own position is the clock once it has played a frame of this
  // segment. Before that the clock waits at the segment's start: the sound starts
  // later than the play command (the output's start-up latency), and a clock that
  // ran ahead on the wall time would lead it by that, then stand still (the
  // monotonic guard) until the sound caught up. The wall clock since the play
  // command only takes over when the output has not reported anything within
  // kWallFloorGraceUs (a stuck or very slow start must not freeze the clock).
  const bool outputPlayed = frame > anchorFrame;
  if (playNs >= 0 && !outputPlayed) {
    const int64_t elapsedUs = (nowNs - playNs) / 1000;
    if (elapsedUs >= kWallFloorGraceUs) {
      const int64_t playUs =
          playPtsUs + static_cast<int64_t>(elapsedUs * rate);
      if (playUs > media) {
        media = playUs;
        lastSource = "play";
      }
    }
  }
  if (correctionUs) {
    *correctionUs = media - lastMediaUs;
  }
  return media;
}

int64_t AudioClockEstimator::DeviceMedia(int64_t nowNs, bool* ok) const {
  if (!haveTs || sampleRate <= 0 || rate <= 0) {
    if (ok) *ok = false;
    return lastMediaUs;
  }
  int64_t frame = tsFrame;
  if (frame < anchorFrame) frame = anchorFrame;
  if (frame > framesWritten) frame = framesWritten;
  if (ok) *ok = true;
  return anchorPtsUs + ((frame - anchorFrame) * 1000000LL) / sampleRate +
         (nowNs - tsNanoTime) / 1000;
}

int64_t AudioClockEstimator::ApplyGuards(int64_t candidateUs, int64_t nowNs,
                                         bool* snapped) {
  if (snapped) *snapped = false;
  // Time since the previous call: the correction is paced by it, not by the number
  // of calls (a pump slower than 5 ms would otherwise lag up to the snap).
  int64_t sinceUs = 5000;
  if (nowNs >= 0 && guardNs >= 0 && nowNs > guardNs) {
    sinceUs = (nowNs - guardNs) / 1000;
  }
  if (nowNs >= 0) guardNs = nowNs;
  if (rate <= 0) {
    lastMediaUs = candidateUs;
    return lastMediaUs;
  }
  const int64_t maxWritten =
      anchorPtsUs +
      ((framesWritten - anchorFrame) * 1000000LL) / std::max(sampleRate, 1);
  if (candidateUs > maxWritten) {
    candidateUs = maxWritten;
  }
  if (candidateUs < lastMediaUs) {
    candidateUs = lastMediaUs;
  }
  const int64_t err = candidateUs - lastMediaUs;
  if (err > 80000) {
    lastMediaUs = candidateUs;
    if (snapped) *snapped = true;
    return lastMediaUs;
  }
  // At most 1.25 times the elapsed time (but never less than the old 5 ms): the
  // clock follows a candidate that moves in real time and still closes an offset
  // gradually instead of jumping.
  const int64_t maxStep =
      std::max<int64_t>(5000, static_cast<int64_t>(sinceUs * 1.25 * std::max(rate, 1.0)));
  const int64_t slew = std::min<int64_t>(err, maxStep);
  lastMediaUs += slew;
  return lastMediaUs;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
