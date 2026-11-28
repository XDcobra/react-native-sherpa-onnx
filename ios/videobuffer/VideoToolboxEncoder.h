#pragma once

#include "encode/EncoderBackend.h"

#include <memory>

namespace sherpa_onnx {
namespace video {

/**
 * VideoToolbox encoder. Two inputs (`SetInputMode` before `Configure`):
 *  - `Buffers` (default, today's export): NV12 `RawFrame`s copied into a new
 *    `CVPixelBuffer` each, encoded and waited for.
 *  - `PixelBufferPool` (the compositor's output, G4): the session is created
 *    with explicit source attributes (420v / 420f, x420 / xf20 for 10-bit
 *    HEVC Main10; IOSurface; Metal compatible), the compositor renders both
 *    planes into buffers of `pixelBufferPool()` (asked again for every frame:
 *    VideoToolbox can replace its pool) and hands them over with
 *    `EncodePixelBuffer`, which does not wait for the frame's output. At most
 *    `kMaxPoolFramesInFlight` frames are inside VideoToolbox at once.
 */
class VideoToolboxEncoder : public EncoderBackend {
 public:
  enum class Mode { Hardware, Software };

  VideoToolboxEncoder();
  explicit VideoToolboxEncoder(Mode mode);
  ~VideoToolboxEncoder() override;
  Mode mode() const { return mode_; }
  Status Configure(const VideoTrackInfo& track, int bitrate) override;
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override;
  Status Flush(std::vector<EncodedPacket>* out) override;
  void Close() override;
  std::vector<uint8_t> CodecConfig() const override;

  bool SetInputMode(EncoderInput mode) override;
  EncoderInput inputMode() const override { return input_; }
  void* pixelBufferPool() const override;
  void* CreatePoolPixelBuffer() override;
  Status EncodePixelBuffer(void* pixelBuffer, int64_t ptsUs,
                           std::vector<EncodedPacket>* out) override;
  Status DrainAvailable(std::vector<EncodedPacket>* out) override;

  static constexpr int kMaxPoolFramesInFlight = 6;
  /** Sessions recreated after VideoToolbox invalidated one (iOS background). */
  int recreations() const { return recreations_; }
  /** Tests: invalidates the session as VideoToolbox does in the background (the next frame finds it gone). */
  void InvalidateSessionForTest();

 private:
  bool RecreateSession();
  int recreations_ = 0;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  Mode mode_ = Mode::Hardware;
  EncoderInput input_ = EncoderInput::Buffers;
};

/**
 * E25 `getHdrExportSupport`: a VideoToolbox HEVC Main10 session with x420
 * source buffers opens here (hardware or software encoder, as the export's
 * own selector would use it).
 */
bool VideoToolboxHevcMain10Available();

/**
 * E25 `dolbyVision: 'regenerate'`: VideoToolbox can generate Dolby Vision
 * per-frame metadata (VTHDRPerFrameMetadataGenerationSession, iOS 18 /
 * macOS 15) and its encoder writes it as an RPU into an HLG Main10 stream.
 * Checked once by encoding two 64x64 frames.
 */
bool VideoToolboxDolbyVisionAvailable();

}  // namespace video
}  // namespace sherpa_onnx
