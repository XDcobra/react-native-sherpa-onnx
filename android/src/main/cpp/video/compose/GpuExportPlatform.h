#pragma once

#include <functional>
#include <memory>
#include <string>

#include "VideoTypes.h"
#include "compose/EncodePipeline.h"
#include "compose/EncoderColour.h"
#include "compose/GpuDecodeSession.h"
#include "compose/GpuDevice.h"
#include "compose/text/TextRaster.h"
#include "decode/DecoderBackend.h"
#include "encode/EncoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * A decoder opened for the GPU export (G5), with the binder that turns its
 * frames into what the renderer samples. The decoder is configured; it runs on
 * the decode-ahead thread (`DecodeAhead`), the binder on the export thread
 * (the device's thread: a SurfaceTexture latch and a plane upload need the
 * GL context there).
 */
struct GpuSourceDecoder {
  std::shared_ptr<DecoderBackend> decoder;
  FrameBinder binder;
  /** Whatever the binder needs alive (a SurfaceTextureInput, an uploader). */
  std::shared_ptr<void> owner;
  /** How frames reach the GPU: "surface-texture", "yuv-target", "pixel-buffer", "upload". */
  std::string path;
  /** The range the decoder hands out (`DecoderBackend::OutputRange`). */
  ColorRange range = ColorRange::Limited;
  /**
   * Frames come out in presentation order (MediaCodec, FFmpeg). VideoToolbox
   * hands B-frame streams out in decode order: a consumer that shows frames
   * as they come (the preview) sorts them first.
   */
  bool presentationOrder = true;
};

/**
 * The platform side of the GPU export: the device, decoders with GPU output,
 * the encoder colour probe and the output sinks. One per export, created on
 * the export thread and used only there (`GpuDevice` is single-threaded).
 *  - Android: GLES 3.0; hardware decoders into a SurfaceTexture where the
 *    colour probe allows it, else CPU frames + upload; encoder input Surface
 *    (API 26+, probed) or readback.
 *  - Apple: Metal; VideoToolbox pixel buffers through the texture cache, else
 *    upload; VideoToolbox pool buffers or readback.
 */
class GpuExportPlatform {
 public:
  virtual ~GpuExportPlatform() = default;
  virtual GpuDevice* device() = 0;
  /** "gles3" / "metal", with the GPU's name, for logs and the export result. */
  virtual std::string description() const = 0;

  /**
   * Opens and configures the decoder of catalog provider `provider` for
   * `track`, in its GPU output mode where it has one (fails like
   * `DecoderBackend::Configure`, so the codec selector tries the next one).
   */
  virtual Result<GpuSourceDecoder> OpenDecoder(const std::string& provider,
                                               const VideoTrackInfo& track) = 0;

  /**
   * Playback (the preview's compositor): decoders opened afterwards are driven
   * by the codec's callbacks where the platform has them (Android MediaCodec,
   * API 28+), so the player's pump does not poll the codec. The export keeps
   * the default (polling).
   */
  virtual void SetCallbackDecoders(bool on) { (void)on; }

  /**
   * Surface encoders (Android API 26+): what the codec's own RGB -> Y'CbCr
   * conversion is, measured once per encoder and declared output
   * (`ProbeSurfaceEncoder`), and the output plan from it (`PlanSurfaceOutput`).
   * Platforms without Surface encoders return the declared output, trusted.
   */
  virtual SurfaceOutputPlan PlanSurfaceOutput(const std::string& encoder, VideoCodec codec,
                                              const OutputColor& declared);

  /**
   * The platform's text engine for E26 texts (CoreText, `StaticLayout`); null
   * where there is none (host fakes), which fails a composition with texts.
   */
  virtual std::unique_ptr<text::TextRasterizer> CreateTextRasterizer();

  /** The sink for an encoder configured for `mode`, writing `output` at `width` x `height`. */
  virtual Result<std::unique_ptr<OutputSink>> MakeSink(EncoderBackend* encoder, EncoderInput mode,
                                                       const OutputColor& output,
                                                       const AffineMap& compensation, int width,
                                                       int height) = 0;
};

using GpuExportPlatformFactory = std::function<Result<std::unique_ptr<GpuExportPlatform>>()>;

/** Called once by the platform's init (Android `nativeInit`, the iOS module, host tests). */
void RegisterGpuExportPlatform(GpuExportPlatformFactory factory);
bool HasGpuExportPlatform();
/** `VIDEO_GPU_UNAVAILABLE` when no platform is registered or its device cannot start. */
Result<std::unique_ptr<GpuExportPlatform>> CreateGpuExportPlatform();

/**
 * The upload path every platform shares: a CPU decoder (FFmpeg, a platform
 * decoder in its CPU mode, a test fake), configured for `track`, whose frames
 * are uploaded as planes (`FrameUploader`) with the track's matrix and the
 * decoder's output range. FFmpeg keeps 10-bit as P010 for it.
 */
Result<GpuSourceDecoder> OpenUploadDecoder(GpuDevice* device, std::unique_ptr<DecoderBackend> decoder,
                                           const VideoTrackInfo& track);

/** A plain sink for any encoder: `ReadbackSink` (NV12 buffers, 3 slots). */
std::unique_ptr<OutputSink> MakeReadbackSink(EncoderBackend* encoder, const OutputColor& output,
                                             int width, int height);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
