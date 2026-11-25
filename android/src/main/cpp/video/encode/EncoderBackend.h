#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

struct RawFrame {
  Nv12View nv12;
  int64_t ptsUs = 0;
};

/**
 * How pictures reach an encoder. Picked with `SetInputMode` before
 * `Configure`: the codec is configured for it (MediaCodec needs
 * `COLOR_FormatSurface` at configure time, VideoToolbox the pool's source
 * attributes at session creation), so a codec selector that configures each
 * candidate switches every candidate before its `Configure`.
 */
enum class EncoderInput {
  /** NV12 `RawFrame`s through `Encode` (today's export; the GPU path's readback). */
  Buffers,
  /**
   * Android (API 26+): the codec's input Surface. The compositor renders into
   * `inputWindow()` as an EGL window surface and presents each frame with its
   * timestamp; the codec converts RGB to YUV itself.
   */
  Surface,
  /**
   * VideoToolbox: buffers from the session's own pixel buffer pool
   * (`pixelBufferPool()`), rendered by the compositor and handed over with
   * `EncodePixelBuffer`.
   */
  PixelBufferPool,
};

const char* EncoderInputName(EncoderInput mode);

class EncoderBackend {
 public:
  virtual ~EncoderBackend() = default;
  virtual Status Configure(const VideoTrackInfo& track, int bitrate) = 0;
  /** Buffers input only. Drains what the encoder has ready after queueing. */
  virtual Status Encode(const RawFrame& frame,
                        std::vector<EncodedPacket>* out) = 0;
  /**
   * Ends the stream and collects everything the encoder still holds. With
   * Surface input the end is `signalEndOfInputStream` (there is no input
   * buffer to flag); with pool input VideoToolbox completes its frames.
   */
  virtual Status Flush(std::vector<EncodedPacket>* out) = 0;
  virtual void Close() = 0;
  /** avcC / hvcC / vpcC (or Annex-B parameter sets) collected from codec-config buffers. */
  virtual std::vector<uint8_t> CodecConfig() const { return {}; }

  /**
   * Picks the input before `Configure` (it stays across `Close`). False when
   * this encoder cannot take that input here (no Surface below API 26, a
   * software encoder, a call after `Configure`); the mode is then unchanged.
   * Every encoder takes `Buffers`.
   */
  virtual bool SetInputMode(EncoderInput mode) { return mode == EncoderInput::Buffers; }
  virtual EncoderInput inputMode() const { return EncoderInput::Buffers; }
  /**
   * Surface input: the codec's input window (`ANativeWindow*`), owned by the
   * encoder, valid from `Configure` until `Close`. Null otherwise.
   */
  virtual void* inputWindow() const { return nullptr; }
  /**
   * Pool input: the session's current `CVPixelBufferPoolRef`, not retained.
   * VideoToolbox may replace its pool (G0: a pool ref cached across frames
   * crashed), so callers ask again for every frame. Null otherwise.
   */
  virtual void* pixelBufferPool() const { return nullptr; }
  /**
   * `PixelBufferPool` mode: a new buffer from the session's pool, +1 retained
   * (the caller releases it), made while the encoder cannot replace its
   * session. Null when there is no pool. The default takes `pixelBufferPool()`
   * as it is (encoders whose pool never goes away).
   */
  virtual void* CreatePoolPixelBuffer() { return nullptr; }
  /**
   * Pool input: encodes a rendered `CVPixelBufferRef` (the encoder retains it
   * for as long as it needs it). Does not wait for the frame's output; that
   * comes through `DrainAvailable` or `Flush`. VideoToolbox takes a null `out`
   * (the GPU export hands buffers over on another thread than it drains on).
   */
  virtual Status EncodePixelBuffer(void* pixelBuffer, int64_t ptsUs,
                                   std::vector<EncodedPacket>* out) {
    (void)pixelBuffer;
    (void)ptsUs;
    (void)out;
    return Status::Fail(kErrComposeInternal, "encoder has no pixel buffer input");
  }
  /**
   * Takes the output the encoder has ready now and never waits. With Surface
   * or pool input the frames go in outside `Encode`, so this is how their
   * packets (and the codec config) come out while frames are still being
   * rendered. Buffers input drains inside `Encode`; nothing is left here.
   */
  virtual Status DrainAvailable(std::vector<EncodedPacket>* out) {
    (void)out;
    return Status::Ok();
  }
};

/** Runtime-detect FFmpeg libvpx-vp9 SW encoder and register it. */
void RegisterBundledVideoSwEncoders();

using EncoderFactory = std::function<std::unique_ptr<EncoderBackend>()>;

void RegisterEncoderFactory(EncoderFactory factory);
EncoderFactory GetEncoderFactory();
void ResetEncoderFactoryForTest();
/** Host tests only. Device init must not advertise this catalog row. */
void RegisterFakeEncoderProvidersForTest();

std::unique_ptr<EncoderBackend> OpenEncoderForProvider(
    const std::string& providerName);

using NamedEncoderOpener =
    std::function<std::unique_ptr<EncoderBackend>(const std::string&)>;
void SetNamedEncoderOpener(NamedEncoderOpener opener);

}  // namespace video
}  // namespace sherpa_onnx
