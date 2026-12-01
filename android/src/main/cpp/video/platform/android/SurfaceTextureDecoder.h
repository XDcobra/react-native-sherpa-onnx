#pragma once

#ifdef __ANDROID__

#include <media/NdkMediaCodec.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {

/**
 * A MediaCodec decoder whose output goes to a SurfaceTexture (G3), for the
 * compositor's GPU input. `Receive` hands out frames that are still the
 * decoder's output buffers (`DecodedRawFrame::gpuImage`, no planes): the
 * decoder keeps decoding ahead into its own buffers, and a frame costs
 * nothing until it is shown. `Render` sends one to the SurfaceTexture; a
 * frame released without `Render` goes back to the decoder unshown.
 *
 * MediaCodec emits in presentation order. Frames handed out before a `Flush`
 * or `Close` are stale afterwards and release nothing.
 *
 * With `callbacks` (playback) the codec runs in MediaCodec's asynchronous
 * mode where the platform has it (API 28+): input slots and decoded buffers
 * come from its callbacks instead of a `dequeue*Buffer` round trip to the
 * codec's thread on every poll. The behaviour seen through `DecoderBackend`
 * is the same in both modes.
 */
class SurfaceTextureDecoder : public DecoderBackend {
 public:
  SurfaceTextureDecoder(std::string codecName, ANativeWindow* window, bool callbacks = false);
  ~SurfaceTextureDecoder() override;

  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& packet) override;
  Status Flush() override;
  Status SignalEnd() override;
  bool Receive(DecodedRawFrame* out) override;
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override;
  void Close() override;
  int submitCount() const override { return submitCount_; }
  int flushCount() const override { return flushCount_; }
  bool IsReclaimed() const override { return reclaimed_; }

  /**
   * Sends `frame` (one this decoder handed out) to the SurfaceTexture. Fails
   * for a stale frame (before the last flush) or one rendered already.
   */
  Status Render(const DecodedRawFrame& frame);

  const std::string& name() const { return name_; }
  /** The visible size the decoder reports (its crop), else the track's. */
  int visibleWidth() const { return visibleWidth_; }
  int visibleHeight() const { return visibleHeight_; }
  /** `color-standard` / `color-range` / `color-transfer` of the output format (0 unknown). */
  int outputStandard() const { return outputStandard_; }
  int outputRange() const { return outputRange_; }
  int outputTransfer() const { return outputTransfer_; }

  struct Codec;

 private:
  void Pump(int64_t timeoutUs);
  void ReadOutputFormat();
  bool Pop(DecodedRawFrame* out);
  ssize_t DequeueInput(int64_t timeoutUs);
  void NoteQueued();

  std::string name_;
  ANativeWindow* window_ = nullptr;
  bool callbacks_ = false;
  std::shared_ptr<Codec> codec_;
  VideoTrackInfo track_;
  std::mutex mu_;
  std::deque<DecodedRawFrame> out_;
  int submitCount_ = 0;
  int flushCount_ = 0;
  bool queued_ = false;
  bool sawEos_ = false;
  bool endQueued_ = false;
  bool reclaimed_ = false;
  int visibleWidth_ = 0;
  int visibleHeight_ = 0;
  int outputStandard_ = 0;
  int outputRange_ = 0;
  int outputTransfer_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
