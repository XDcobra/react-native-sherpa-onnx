#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "codec/CodecTypes.h"
#include "core/AlignedBuffer.h"

namespace sherpa_onnx {
namespace video {

struct DecodedRawFrame {
  AlignedBuffer storage;
  Nv12View view;
  int64_t ptsUs = 0;
  int64_t presentationIndex = -1;
  /**
   * GPU input path only (G3), set by decoders in a GPU output mode:
   *  - a platform image instead of planes in `storage` (a retained
   *    `CVPixelBuffer`, an unrendered MediaCodec output buffer), released
   *    with this pointer;
   *  - `bitDepth` 10 with 16-bit planes in `storage` (`view` strides in
   *    bytes), MSB-aligned like P010.
   * The CPU path never sees either: its decoders keep the defaults.
   */
  std::shared_ptr<void> gpuImage;
  int bitDepth = 8;
};

/**
 * The decoder's session is gone (VideoToolbox invalidates it while the app is in the
 * background: `kVTInvalidSessionErr`, the code "invalid-session"). The decoder is not
 * broken: a new instance decodes the stream again from a keyframe. Frame access and
 * the CPU export open it again (`VideoEntry::TryReopenAfterSessionLoss`); the GPU export
 * starts the attempt over (`VIDEO_EXPORT_RESTART`); the preview opens it again and
 * restarts the picture at its position (the platform renderers through
 * `IVideoRenderer::TakeFailure`, the compositor through `IVideoRenderer::onDecoderLost`).
 */
using codec::kDecoderSessionLostCode;
inline bool IsDecoderSessionLost(const Status& st) {
  return st.errorCode == kDecoderSessionLostCode;
}

class DecoderBackend {
 public:
  virtual ~DecoderBackend() = default;
  virtual Status Configure(const VideoTrackInfo& track) = 0;
  /**
   * Queue one packet. Answers kErrTryAgain when the decoder's input queue is
   * full (it frees a slot by emitting a frame); the caller drains output and
   * submits the same packet again.
   */
  virtual Status Submit(const EncodedPacket& packet) = 0;
  /**
   * A seek: drops every frame of the old position, also those still in flight
   * or already decoded and not received. After it, Receive hands out only
   * frames of packets submitted after the flush.
   */
  virtual Status Flush() = 0;
  /**
   * Push EOS so delayed SW decoders (ffmpeg FF_THREAD_FRAME) emit held frames.
   * Must not discard already-queued output. Default: no-op.
   */
  virtual Status SignalEnd() { return Status::Ok(); }
  /** Pop one decoded frame; returns false if the output queue is empty. */
  virtual bool Receive(DecodedRawFrame* out) = 0;
  /**
   * Pop one decoded frame, blocking up to `timeoutUs` for decoder output.
   * Default: non-blocking `Receive`. HW backends override (MediaCodec dequeue
   * timeout / VideoToolbox wait-for-async).
   */
  virtual bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) {
    (void)timeoutUs;
    return Receive(out);
  }
  virtual void Close() = 0;
  virtual int submitCount() const = 0;
  virtual int flushCount() const = 0;
  virtual bool IsReclaimed() const { return false; }
  /**
   * Range of the NV12 this decoder hands out for `track`. Software decoders
   * pass the stream's range through; a decoder that rescales to one range
   * (VideoToolbox is asked for video range) overrides this, so colour
   * conversion reads the buffer it really gets.
   */
  virtual ColorRange OutputRange(const VideoTrackInfo& track) const {
    return track.range;
  }
  /**
   * False where a 10-bit stream is narrowed to the 8-bit NV12 by a decoder
   * whose handling of an HDR transfer curve is not under this code's control
   * (VideoToolbox). An export then does not claim the curve for those pixels.
   */
  virtual bool KeepsHdrTransfer(const VideoTrackInfo& track) const {
    (void)track;
    return true;
  }
};

using DecoderFactory = std::function<std::unique_ptr<DecoderBackend>()>;

void RegisterDecoderFactory(DecoderFactory factory);
DecoderFactory GetDecoderFactory();
void ResetDecoderFactoryForTest();
/** Host tests only. Device init must not advertise this catalog row. */
void RegisterFakeDecoderProvidersForTest();

/**
 * Register a platform MediaCodec / VT / fake provider into the codec catalog.
 * `profiles`: the decoder's listed profiles (`MediaCodecInfo` numbering, see
 * `codec/CodecProfiles.h`); they set the bit depth of the GPU input path.
 */
void RegisterNamedVideoCodec(const char* name, const char* codec, bool encoder,
                             bool hardware, int minW, int minH, int maxW,
                             int maxH, int alignW, int alignH,
                             int64_t maxBlocks, int blockW, int blockH,
                             int maxInstances, double fps1080Low,
                             const std::vector<int>& profiles = {},
                             bool hdrEditing = false, bool hlgEditing = false);

/** Open a decoder for a catalog provider (fake / ffmpeg / MediaCodec / VT). */
std::unique_ptr<DecoderBackend> OpenDecoderForProvider(
    const std::string& providerName);

using NamedDecoderOpener =
    std::function<std::unique_ptr<DecoderBackend>(const std::string&)>;
void SetNamedDecoderOpener(NamedDecoderOpener opener);

/** Runtime-detect FFmpeg h264/hevc/vp9 SW decoders and register them. */
void RegisterBundledVideoSwDecoders();

}  // namespace video
}  // namespace sherpa_onnx
