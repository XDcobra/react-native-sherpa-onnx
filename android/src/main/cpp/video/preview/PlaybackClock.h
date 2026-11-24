#pragma once

#include <cstdint>

namespace sherpa_onnx {
namespace video {
namespace preview {

class IPlaybackClock {
 public:
  virtual ~IPlaybackClock() = default;
  virtual int64_t NowMediaUs() = 0;
  virtual void SetRate(double rate, int64_t atMediaUs) = 0;
  virtual bool audioMastered() const = 0;
};

class MonotonicClock : public IPlaybackClock {
 public:
  void SetNowNsForTest(int64_t ns) { nowNsOverride_ = ns; }
  int64_t NowMediaUs() override;
  void SetRate(double rate, int64_t atMediaUs) override;
  bool audioMastered() const override { return false; }

 private:
  int64_t NowNs() const;
  int64_t anchorMediaUs_ = 0;
  int64_t anchorNs_ = 0;
  double rate_ = 0;
  int64_t nowNsOverride_ = -1;
};

struct AudioClockEstimator {
  int64_t anchorPtsUs = 0;
  int64_t anchorFrame = 0;
  int64_t framesWritten = 0;
  int64_t tsFrame = -1;
  int64_t tsNanoTime = 0;
  int sampleRate = 48000;
  double rate = 0;
  int64_t lastMediaUs = 0;
  bool haveTs = false;
  int64_t playNs = -1;
  int64_t playPtsUs = 0;
  int64_t playHeadFrame = 0;
  mutable const char* lastSource = "head";
  /**
   * The wall clock since the play command is a floor under the device's own
   * position (it covers the start before the output reports a timestamp). With
   * the output's timestamps it also lifts the clock above what is heard by the
   * output's latency (the sound starts later than the play command and sits in
   * the output's buffers): the picture then leads the sound by that latency.
   * False: the floor only applies until the first timestamp (a composition's
   * preview: the picture led by the output's latency with it).
   */
  bool wallFloor = true;
  /** False: `ApplyGuards` follows the candidate (still monotonic, still below what was written) instead of slewing 5 ms per call, which lags a pump slower than 5 ms by up to its 80 ms snap. */
  bool slew = true;

  void ResetSegment(int64_t ptsUs, int64_t writtenAtStart, int64_t nowNs = -1);
  void OnTimestamp(int64_t framePosition, int64_t nanoTime);
  void OnHead(int64_t playbackHeadFrames);
  int64_t Media(int64_t nowNs, int64_t* correctionUs = nullptr) const;
  /**
   * The media time the audio output plays at host time `nowNs`, from its own
   * timestamps only (no wall-clock floor, no guards). `*ok` is false until the
   * output reported one. Independent of what the video was scheduled against.
   */
  int64_t DeviceMedia(int64_t nowNs, bool* ok) const;
  int64_t ApplyGuards(int64_t candidateUs, int64_t nowNs, bool* snapped);
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
