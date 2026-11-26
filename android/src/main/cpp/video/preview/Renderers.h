#pragma once

#include <cstdint>
#include <functional>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

struct VideoRenderStats {
  int64_t rendered = 0;
  int64_t dropped = 0;
  double avOffsetMsMean = 0;
};

class IVideoRenderer {
 public:
  virtual ~IVideoRenderer() = default;
  virtual Status Configure(const VideoTrackInfo& track) = 0;
  virtual Status Submit(const EncodedPacket& pkt, bool displayFlag,
                        uint64_t gen) = 0;
  virtual bool ReadyForMore() const = 0;
  virtual void Flush(uint64_t gen) = 0;
  /** Hide decoded frames with pts < tUs until the first displayable frame. */
  virtual void SetPrerollUntil(int64_t tUs) { (void)tUs; }
  /**
   * The frame an exact seek lands on (its pts), told before its first packet is
   * submitted. A renderer that never sees its decoder's output (it hands the
   * packets, in decode order, to a display that decodes them itself) reports
   * this frame as the first one shown once its packet is queued. The first
   * packet it queues for display is not that frame after a seek to a B-frame:
   * it is the reference frame decoded ahead of the target and presented after
   * it. Renderers that report decoded frames (in presentation order) ignore it.
   * The flush before a seek clears it; a keyframe seek does not tell it (its
   * first packet, the keyframe, is the first frame shown).
   */
  virtual void ExpectFirstFrame(int64_t ptsUs) { (void)ptsUs; }
  virtual void SignalEos(uint64_t gen) = 0;
  virtual void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) {
    (void)clockUs;
    (void)nowNs;
    (void)vsyncNs;
  }
  virtual VideoRenderStats stats() const = 0;
  virtual void Close() = 0;

  /**
   * A failure the renderer noticed while it was fed (inside `Submit`, on the feeder's
   * stack) and cannot report from there: the player asks for it after the feeders
   * returned and handles it as a renderer failure (a seek from a keyframe, or an error
   * event when it repeats). Returns false when there is none.
   */
  virtual bool TakeFailure(Status* out) {
    (void)out;
    return false;
  }

  std::function<void(uint64_t gen, int64_t ptsUs)> onFirstFrameShown;
  std::function<void(uint64_t gen, int64_t ptsUs)> onFrameShown;
  std::function<void(uint64_t gen)> onEos;
  std::function<void(Status)> onFailed;
};

class IAudioRenderer {
 public:
  virtual ~IAudioRenderer() = default;
  virtual Status Open(int sampleRate, int channels) = 0;
  virtual void Start() = 0;
  virtual void Pause() = 0;
  /**
   * Everything of the current sound has been written: the output plays what it holds
   * and then stops, without running dry while started (the platform counts that as an
   * underrun). The next Flush + Start plays again. No-op where the output has no such
   * notion.
   */
  virtual void EndOfStream() {}
  virtual void Flush(uint64_t gen) = 0;
  virtual void SetVolume(float v) = 0;
  virtual int64_t queuedFrames() const = 0;
  virtual int Write(const float* data, int frames, int64_t ptsUs) = 0;
  virtual void Close() = 0;
  virtual bool Timestamp(int64_t* framePosition, int64_t* nanoTime) {
    (void)framePosition;
    (void)nanoTime;
    return false;
  }
  virtual int64_t HeadPosition() { return 0; }
  virtual int64_t FramesWritten() { return 0; }
  /**
   * The output has played everything written to it (the end of the sound reached the
   * speaker). Asked while the clip's sound ended before the picture does, or where
   * there is no picture, to hold the end back until the sound it still buffers is out.
   * An output without a notion of it reports true.
   */
  virtual bool PlayedOut() { return true; }
  /**
   * How often the platform output ran out of sound while it played (AudioTrack's
   * underrun count), or -1 when the output keeps no such count: the player then
   * counts the times it played out everything written while playing and
   * nothing new came for 50 ms.
   */
  virtual int64_t UnderrunCount() { return -1; }

  std::function<void(Status)> onFailed;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
