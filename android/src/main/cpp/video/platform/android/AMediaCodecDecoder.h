#pragma once

#ifdef __ANDROID__

#include "decode/DecoderBackend.h"

#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace sherpa_onnx {
namespace video {

class AMediaCodecDecoder : public DecoderBackend {
 public:
  AMediaCodecDecoder();
  ~AMediaCodecDecoder() override;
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
  ColorRange OutputRange(const VideoTrackInfo& track) const override;
  void SetAllowedCodecName(std::string name) { allowedName_ = std::move(name); }

  static void ApplyCsd(AMediaFormat* fmt, VideoCodec codec,
                       const std::vector<uint8_t>& config);

 private:
  Status CopyImageToFrame(AImage* image, DecodedRawFrame* out, int64_t ptsUs);
  void PumpCodec(int64_t timeoutUs);
  void DrainImages();
  void DiscardImages();
  bool PopDecoded(DecodedRawFrame* out);

  AMediaCodec* codec_ = nullptr;
  AImageReader* reader_ = nullptr;
  ANativeWindow* window_ = nullptr;
  VideoTrackInfo track_;
  std::string allowedName_;
  int submitCount_ = 0;
  int flushCount_ = 0;
  bool configured_ = false;
  bool queuedSinceStart_ = false;
  bool sawEos_ = false;
  bool reclaimed_ = false;
  bool loggedUvMinlen_ = false;
  bool loggedCopyPath_ = false;
  void ReadOutputColorRange();
  /** `color-range` of the codec's output format: 0 not reported, 1 full,
   *  2 limited (MediaFormat.COLOR_RANGE_*). */
  std::atomic<int> outputRange_{0};
  std::atomic<uint64_t> imageGen_{0};
  std::atomic<uint64_t> outputsSeen_{0};  // decoder output buffers dequeued
  std::mutex outMu_;
  std::condition_variable outCv_;
  std::deque<int64_t> pendingPtsUs_;
  std::deque<DecodedRawFrame> out_;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
