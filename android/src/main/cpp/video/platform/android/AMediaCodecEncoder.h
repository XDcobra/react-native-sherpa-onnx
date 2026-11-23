#pragma once

#ifdef __ANDROID__

#include "encode/EncoderBackend.h"
#include "encode/EosDrainWait.h"

#include <string>
#include <vector>

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

namespace sherpa_onnx {
namespace video {

class AMediaCodecEncoder : public EncoderBackend {
 public:
  AMediaCodecEncoder();
  ~AMediaCodecEncoder() override;
  Status Configure(const VideoTrackInfo& track, int bitrate) override;
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override;
  Status Flush(std::vector<EncodedPacket>* out) override;
  void Close() override;
  std::vector<uint8_t> CodecConfig() const override { return codecConfig_; }
  void SetAllowedCodecName(std::string name) { allowedName_ = std::move(name); }

 private:
  void TakeConfigFromOutputFormat();
  EncoderPoll PollOutput(std::vector<EncodedPacket>* out, int64_t timeoutUs);
  Status DrainOutputs(std::vector<EncodedPacket>* out);
  Status DrainUntilEndOfStream(std::vector<EncodedPacket>* out);

  /** Free input buffer index; -1 on a stall, -2 when draining failed. */
  ssize_t AcquireInputSlot(std::vector<EncodedPacket>* out, Status* drainStatus);

  AMediaCodec* codec_ = nullptr;
  std::string allowedName_;
  bool configured_ = false;
  bool sawEos_ = false;
  int64_t outputsSeen_ = 0;
  int fps_ = 30;
  std::vector<uint8_t> codecConfig_;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif
