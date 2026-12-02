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
   * The pump's pace while this renderer plays a picture without sound, µs
   * (0: the player's own, half a frame). A renderer whose view queues the
   * compressed frames and shows them by the clock itself (an iOS sample buffer
   * display layer) needs the pump only to top the queue up and to notice the
   * end. Rounds that fed packets keep the busy pace.
   */
  virtual int64_t PlayingPumpIntervalUs() const { return 0; }

  /**
   * A renderer whose decoder announces free input slots (MediaCodec's
   * callback mode) calls `fn` then, and returns true from
   * `WakesPumpOnInput()`: the pump does not poll after a round that fed
   * packets. Set once when the renderer is installed.
   */
  virtual void SetPumpWake(std::function<void()> fn) { (void)fn; }
  virtual bool WakesPumpOnInput() const { return false; }

  /**
   * E5: a renderer that plays a composition decodes and orders its output
   * frames itself (`StartSequence`) instead of being fed packets: the player
   * starts it at an output time and the frames come out in output order,
   * blanks included, timed against the player's clock.
   */
  virtual bool IsSequenceRenderer() const { return false; }
  /**
   * Exact seek on the output timeline: the first frame shown is the one nearest
   * `tUs`. `soft`: a restart of the feed while the clock runs (an updated
   * composition): the frames are timed against the clock like any other and no
   * first-frame event is made.
   */
  virtual Status StartSequence(int64_t tUs, uint64_t gen, bool soft) {
    (void)tUs;
    (void)gen;
    (void)soft;
    return Status::Fail(kErrComposeInternal, "renderer does not play compositions");
  }

  /**
   * A failure the renderer noticed while it was fed (inside `Submit`, on the feeder's
   * stack) and cannot report from there: the player asks for it after the feeders
   * returned and handles it as a renderer failure (a seek from a keyframe, or an error
   * event when it repeats). Returns false when there is none. Used by the renderers the
   * player feeds packets to (a decoder that lost its session, opened again inside
   * `Submit`); the compositor decodes on its own threads and uses `onDecoderLost`.
   */
  virtual bool TakeFailure(Status* out) {
    (void)out;
    return false;
  }

  std::function<void(uint64_t gen, int64_t ptsUs)> onFirstFrameShown;
  std::function<void(uint64_t gen, int64_t ptsUs)> onFrameShown;
  /**
   * A frame was handed to the display: its time on the player's clock and the
   * host time (ns) it was asked to be presented at (0: at once, a first frame).
   */
  std::function<void(uint64_t gen, int64_t ptsUs, int64_t presentAtNs)> onFramePresented;
  std::function<void(uint64_t gen)> onEos;
  std::function<void(Status)> onFailed;
  /**
   * The decoder lost its session (VideoToolbox after the background) and is
   * being opened again: the frames fed since are gone, the player restarts the
   * picture at its position (a seek). Raised by the compositor, which opens its
   * decoders again on its render thread and counts the losses itself; a renderer
   * fed packets reports the loss through `TakeFailure` instead.
   */
  std::function<void(uint64_t gen)> onDecoderLost;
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
   * The output keeps playing across the end of a looping clip: the feeder writes the
   * clip's sound again right behind its end, with no stop and flush, so the sound
   * of the next run starts at once instead of after the output's start-up latency.
   */
  virtual bool SupportsContinuousLoop() { return false; }
  /**
   * How often the platform output ran out of sound while it played (AudioTrack's
   * underrun count), or -1 when the output keeps no such count: the player then
   * counts the times it played out everything written while playing and
   * nothing new came for 50 ms.
   */
  virtual int64_t UnderrunCount() { return -1; }

  std::function<void(Status)> onFailed;
  /**
   * The platform dropped what the output held (iOS: the sample buffer renderer
   * flushed itself, e.g. on a route or output change). Called on any thread;
   * the owner feeds the output again from the position. Set before the output
   * plays and not changed while it does.
   */
  std::function<void()> onOutputReset;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
