#pragma once

#include "preview/LateFrameCounter.h"
#include "preview/Renderers.h"
#include "decode/DecoderBackend.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>

#ifdef __OBJC__
@class AVSampleBufferDisplayLayer;
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

/** SW-tier preview: selected DecoderBackend → NV12 CVPixelBuffer → layer. */
class DecodedSampleBufferRenderer : public IVideoRenderer {
 public:
  DecodedSampleBufferRenderer();
  ~DecodedSampleBufferRenderer() override;
  void SetLayer(void* layer);
  void SetDecoder(std::shared_ptr<DecoderBackend> decoder);
  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& pkt, bool displayFlag,
                uint64_t gen) override;
  bool ReadyForMore() const override;
  /** Hides decoded frames before tUs whose packet it was not told about. */
  void SetPrerollUntil(int64_t tUs) override;
  void Flush(uint64_t gen) override;
  /** Drains the frames the decoder still holds (it is told the stream ended). */
  void SignalEos(uint64_t gen) override;
  /** Reports EOS once the clock reached the last queued frame (not on queue). */
  void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) override;
  VideoRenderStats stats() const override { return stats_; }
  void Close() override;
  bool TakeFailure(Status* out) override;

 private:
  Status EnqueueFrame(const DecodedRawFrame& fr);
  /** Hands what the decoder emitted to the layer, each frame shown or hidden by its pts. */
  Status EnqueueDecoded();
  /** Keeps `st` for the player (`TakeFailure`) and returns it. */
  Status NoteFailure(Status st);

  void* layer_ = nullptr;
  void* pool_ = nullptr;  // CVPixelBufferPoolRef
  std::shared_ptr<DecoderBackend> decoder_;
  VideoTrackInfo track_;
  uint64_t gen_ = 0;
  bool firstShown_ = false;
  // Whether each submitted packet is shown, by pts, until its frame comes out.
  std::map<int64_t, bool> displayByPts_;
  int64_t prerollUntilUs_ = 0;
  bool endSignaled_ = false;
  VideoRenderStats stats_{};
  /** Frames handed to the layer after their time: shown late or dropped. */
  LateFrameCounter late_;
  int64_t frameUs_ = 33'333;
  // EOS waits until the clock has shown the last queued frame.
  int64_t lastQueuedPtsUs_ = 0;
  bool eosPending_ = false;
  uint64_t eosGen_ = 0;
  // A decoder that lost its session: the failure waits here until the player asks for
  // it (it cannot be reported from inside Submit, the feeder's stack).
  std::mutex failureMu_;
  std::optional<Status> failure_;
  // The decoder lost its session and opening it again failed: every packet fails.
  bool reopenFailed_ = false;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
