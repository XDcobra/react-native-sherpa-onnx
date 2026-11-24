#pragma once

#include <cstdint>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * The end of a clip's sound. Once the feeder has written its last frame the
 * output keeps playing what it holds and then runs dry; a started output that
 * runs dry is an underrun for the platform, although nothing is missing. The
 * player tells the output once that the stream ended (it plays what it holds and
 * stops), before it drains: pausing at the moment it has played everything is
 * too late, the starvation is counted when the buffer empties.
 */
class AudioDrain {
 public:
  /**
   * `fed`: the feeder reported its end for this generation (everything it wrote
   * is in the output); `written`: frames written to the output. True once per
   * run, at the moment to end the stream.
   */
  bool ShouldEnd(bool fed, int64_t written) {
    if (ended_ || !fed || written <= 0) return false;
    ended_ = true;
    return true;
  }
  /** The stream was ended: a start would play an output that has nothing left. */
  bool ended() const { return ended_; }
  /** A flush / new start of the feeds. */
  void Reset() { ended_ = false; }

 private:
  bool ended_ = false;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
