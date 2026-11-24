#pragma once

#include <deque>

#include "encode/EncoderBackend.h"

namespace sherpa_onnx {
namespace video {

/**
 * Host-test encoder: copies a dummy NAL per input frame. Takes all three
 * inputs. With Surface input there is no window to render into: the test's
 * sink calls `PresentForTest` where a real one would swap the encoder surface.
 */
class FakeEncoder : public EncoderBackend {
 public:
  /** How the fake behaves; the default is the plain byte-buffer encoder. */
  struct Behaviour {
    /** The config shows up after this many frames went in; 0 = at Configure, -1 = at Flush. */
    int configAfterFrames = 0;
    /** Surface / pool input: a frame's packet comes out this many frames later (or at Flush). */
    int outputLag = 0;
    bool acceptSurface = true;
    bool acceptPool = true;
    /** `Configure` fails (a broken candidate). */
    bool failConfigure = false;
  };

  Status Configure(const VideoTrackInfo& track, int bitrate) override;
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override;
  Status Flush(std::vector<EncodedPacket>* out) override;
  void Close() override;
  std::vector<uint8_t> CodecConfig() const override { return codecConfig_; }

  bool SetInputMode(EncoderInput mode) override;
  EncoderInput inputMode() const override { return mode_; }
  void* inputWindow() const override;
  void* pixelBufferPool() const override;
  Status EncodePixelBuffer(void* pixelBuffer, int64_t ptsUs,
                           std::vector<EncodedPacket>* out) override;
  Status DrainAvailable(std::vector<EncodedPacket>* out) override;

  /** Surface input: what a swap of the encoder surface does (one frame in). */
  Status PresentForTest(int64_t ptsUs);

  void SetBehaviourForTest(const Behaviour& b) { behaviour_ = b; }
  int encodeCount() const { return encodeCount_; }
  int flushCount() const { return flushCount_; }
  bool configured() const { return configured_; }
  /** Pool input: the buffers handed over, in order. */
  const std::vector<void*>& pixelBuffersForTest() const { return pixelBuffers_; }
  /** Every input frame's pts, in the order it went in. */
  const std::vector<int64_t>& inputPtsForTest() const { return inputPts_; }

 private:
  Status TakeFrame(int64_t ptsUs, std::vector<EncodedPacket>* out);
  EncodedPacket MakePacket(int64_t ptsUs);
  void MaybeConfig();

  VideoTrackInfo track_;
  Behaviour behaviour_;
  EncoderInput mode_ = EncoderInput::Buffers;
  bool configured_ = false;
  bool ended_ = false;
  int encodeCount_ = 0;
  int flushCount_ = 0;
  int keyInterval_ = 15;
  int windowToken_ = 0;
  int poolToken_ = 0;
  std::deque<int64_t> queued_;
  std::vector<void*> pixelBuffers_;
  std::vector<int64_t> inputPts_;
  std::vector<uint8_t> codecConfig_;
};

}  // namespace video
}  // namespace sherpa_onnx
