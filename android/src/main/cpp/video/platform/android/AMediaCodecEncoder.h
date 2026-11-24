#pragma once

#ifdef __ANDROID__

#include "encode/EncoderBackend.h"
#include "encode/EosDrainWait.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

namespace sherpa_onnx {
namespace video {

/**
 * A MediaCodec encoder. Two inputs (`SetInputMode` before `Configure`):
 *  - `Buffers` (default, today's export): NV12 byte buffers through `Encode`,
 *    output drained in the same call.
 *  - `Surface` (API 26+, the compositor's output, G4): `COLOR_FormatSurface`
 *    and `AMediaCodec_createInputSurface`. The compositor renders into
 *    `inputWindow()` and presents each frame with its timestamp; the codec
 *    takes frames asynchronously. A drain thread collects the output as it
 *    comes, so `eglSwapBuffers` on a full input queue never waits on a
 *    consumer that is the same thread (it would hang). `DrainAvailable`
 *    hands over what the thread collected; `Flush` is
 *    `signalEndOfInputStream` and waits for the end-of-stream buffer.
 * The colour aspects are always set on a Surface encoder (BT.709 limited SDR
 * unless the track says otherwise), so the stream says what the converter
 * was told. 10-bit (RGBA1010102 input) asks for HEVC Main10, and the codec
 * config's SPS must say Main10, else the stream is refused before any file is
 * written (an encoder may accept the profile and still write Main).
 */
class AMediaCodecEncoder : public EncoderBackend {
 public:
  AMediaCodecEncoder();
  ~AMediaCodecEncoder() override;
  Status Configure(const VideoTrackInfo& track, int bitrate) override;
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override;
  Status Flush(std::vector<EncodedPacket>* out) override;
  void Close() override;
  std::vector<uint8_t> CodecConfig() const override;
  void SetAllowedCodecName(std::string name) { allowedName_ = std::move(name); }

  bool SetInputMode(EncoderInput mode) override;
  EncoderInput inputMode() const override { return mode_; }
  void* inputWindow() const override { return inputWindow_; }
  Status DrainAvailable(std::vector<EncodedPacket>* out) override;

  /** Surface input: output buffers seen so far (frames the codec consumed). */
  int64_t outputsSeen() const;

 private:
  void TakeConfigFromOutputFormat();
  EncoderPoll PollOutput(std::vector<EncodedPacket>* out, int64_t timeoutUs);
  Status DrainOutputs(std::vector<EncodedPacket>* out);
  Status DrainUntilEndOfStream(std::vector<EncodedPacket>* out);

  /** Free input buffer index; -1 on a stall, -2 when draining failed. */
  ssize_t AcquireInputSlot(std::vector<EncodedPacket>* out, Status* drainStatus);

  Status ConfigureSurface(AMediaFormat* fmt, const VideoTrackInfo& track);
  void DrainThread();
  void StopDrainThread();
  void SetConfig(const uint8_t* begin, const uint8_t* end, bool append);

  AMediaCodec* codec_ = nullptr;
  std::string allowedName_;
  EncoderInput mode_ = EncoderInput::Buffers;
  ANativeWindow* inputWindow_ = nullptr;
  bool configured_ = false;
  bool sawEos_ = false;
  bool tenBit_ = false;
  std::atomic<int64_t> outputsSeen_{0};
  int fps_ = 30;
  std::vector<uint8_t> codecConfig_;

  // Surface input: the drain thread and what it collected.
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::thread drain_;
  bool stop_ = false;
  bool threadEos_ = false;
  Status threadStatus_;
  std::vector<EncodedPacket> collected_;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif
