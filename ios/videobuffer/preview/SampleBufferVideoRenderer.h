#pragma once

#include "preview/LateFrameCounter.h"
#include "preview/Renderers.h"

#ifdef __OBJC__
@class AVSampleBufferDisplayLayer;
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

class SampleBufferVideoRenderer : public IVideoRenderer {
 public:
  SampleBufferVideoRenderer();
  ~SampleBufferVideoRenderer() override;
  void SetLayer(void* layer);
  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& pkt, bool displayFlag,
                uint64_t gen) override;
  bool ReadyForMore() const override;
  /**
   * The display layer's queue holds the compressed frames and the
   * synchronizer times them: a round every 50 ms keeps it filled and notices
   * the end soon enough.
   */
  int64_t PlayingPumpIntervalUs() const override { return 50'000; }
  /**
   * The frame an exact seek lands on. The layer decodes the packets itself and
   * shows them in presentation order, so the first frame shown is reported
   * when this frame's packet is queued, not with the first packet queued for
   * display (after a seek to a B-frame, the reference frame presented after it).
   */
  void ExpectFirstFrame(int64_t ptsUs) override;
  void Flush(uint64_t gen) override;
  void SignalEos(uint64_t gen) override;
  /** Reports EOS once the clock reached the last queued frame (not on queue). */
  void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) override;
  VideoRenderStats stats() const override { return stats_; }
  void Close() override;

 private:
  void* layer_ = nullptr;
  const void* formatDesc_ = nullptr;  // CMVideoFormatDescriptionRef
  VideoTrackInfo track_;
  void ReportFirstFrame();
  void ResetFirstFrame();

  uint64_t gen_ = 0;
  bool firstShown_ = false;
  // The first frame shown: the lowest pts queued for display since the flush,
  // reported once the frame the seek lands on is queued (expectFirstUs_).
  bool expectFirst_ = false;
  int64_t expectFirstUs_ = 0;
  bool queuedForDisplay_ = false;
  int64_t lowestQueuedUs_ = 0;
  // Frames queued after the target while none at or before it was seen, and the
  // time of the first (FirstFrameBound.h).
  int pastTargetQueued_ = 0;
  int64_t pastTargetSinceNs_ = 0;
  VideoRenderStats stats_{};
  /** Frames handed to the layer after their time: shown late or dropped. */
  LateFrameCounter late_;
  int64_t frameUs_ = 33'333;
  // EOS waits until the clock has shown the last queued frame.
  int64_t lastQueuedPtsUs_ = 0;
  bool eosPending_ = false;
  uint64_t eosGen_ = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
