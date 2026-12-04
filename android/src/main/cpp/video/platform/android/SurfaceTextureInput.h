#pragma once

#ifdef __ANDROID__

#include <cstdint>
#include <memory>
#include <string>

#include "compose/ExternalColour.h"
#include "compose/GpuDecodeSession.h"
#include "compose/probe/ProbeClips.h"
#include "platform/android/GlesGpuDevice.h"
#include "platform/android/SurfaceTextureBridge.h"
#include "platform/android/SurfaceTextureDecoder.h"

namespace sherpa_onnx {
namespace video {

/**
 * One hardware decoder feeding the compositor through a SurfaceTexture (G3):
 * the external texture (`GlesGpuDevice::ImportExternal`, bound by `GlName`),
 * its SurfaceTexture and the decoder rendering into it. `binder()` turns the
 * decoder's frames into `FrameBinding`s for a `compose::GpuDecodeSession`:
 * render the one frame, wait for it, latch it, and bind the texture with its
 * transform and the colour plan of this decoder (`ExternalPlan`, from the
 * probe).
 *
 * A SurfaceTexture holds one image. While a binding's lease is alive (the GPU
 * may still sample the image) the next frame is not rendered: the binder
 * answers `VIDEO_TRY_AGAIN`. Everything runs on the device's thread.
 */
class SurfaceTextureInput {
 public:
  /**
   * `latch`: the faster latch the probe measured for this decoder (`ExternalProbeReport`).
   * `callbacks`: the decoder runs in MediaCodec's asynchronous mode (playback).
   */
  static Result<std::unique_ptr<SurfaceTextureInput>> Create(compose::GlesGpuDevice* device,
                                                             const std::string& decoderName,
                                                             const compose::ExternalPlan& plan,
                                                             const VideoTrackInfo& track,
                                                             LatchPath latch = LatchPath::Java,
                                                             bool callbacks = false);
  ~SurfaceTextureInput();

  std::shared_ptr<SurfaceTextureDecoder> decoder() const { return decoder_; }
  compose::FrameBinder binder();
  SurfaceTextureSink* sink() const { return sink_.get(); }

  struct Stats {
    int64_t latched = 0;
    /** Latches whose `getTimestamp()` was not the rendered frame's pts x 1000. */
    int64_t timestampMismatches = 0;
    /** Latches whose transform had the crop shrink removed. */
    int64_t shrinkRemoved = 0;
    double latchMsTotal = 0;
    float lastTransform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  };
  const Stats& stats() const { return stats_; }

 private:
  SurfaceTextureInput() = default;
  Result<compose::FrameBinding> Bind(DecodedRawFrame&& frame);

  compose::GlesGpuDevice* device_ = nullptr;
  uint32_t texture_ = 0;
  std::unique_ptr<SurfaceTextureSink> sink_;
  std::shared_ptr<SurfaceTextureDecoder> decoder_;
  compose::ExternalPlan plan_;
  VideoTrackInfo track_;
  /** The lease of the latched image; alive while the GPU may sample it. */
  std::weak_ptr<void> held_;
  Stats stats_;
};

/** What the colour probe measured for one decoder and one clip (reports, logs). */
struct ExternalProbeReport {
  std::string decoder;
  std::string clip;
  bool decoded = false;
  std::string error;
  compose::ExternalPlan driverRgb;
  compose::ExternalPlan yuvTarget;
  bool yuvTargetProbed = false;
  /** The plan the decoder's streams of this kind use. */
  compose::ExternalPlan chosen;
  int64_t timestampNs = 0;
  int64_t expectedTimestampNs = 0;
  float transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  /** Median latch time per path (render -> latched), ms; -1 not measured. */
  double latchMsJava = -1;
  double latchMsNdk = -1;
  LatchPath latchPath = LatchPath::Java;
  int outputStandard = 0;
  int outputRange = 0;
  int outputTransfer = 0;
  /**
   * High bit depth only: a textured clip through the chosen plan against
   * every code of a reference decode (largest error in codes; -1 not run).
   * Above the bound the decoder does not reproduce the stream and the plan
   * becomes upload.
   */
  double detailLumaError = -1;
  double detailChromaError = -1;
  /**
   * The driver's chroma siting against the stream's (H.264 / HEVC: left,
   * centre), x and y, as raw YUV_target samples and through its RGB; each is
   * applied to its plan.
   */
  compose::ChromaPhase yuvChromaX;
  compose::ChromaPhase yuvChromaY;
  compose::ChromaPhase driverChromaX;
  compose::ChromaPhase driverChromaY;
  /** One line for logs and the device report. */
  std::string Line() const;
};

/**
 * Runs the probe: decodes `clip` with `decoderName` through the SurfaceTexture
 * path, samples it with `samplerExternalOES` and, where the device has
 * `GL_EXT_YUV_target`, raw; fits both and picks the plan (YUV_target when it
 * fits, else the driver's RGB as is or undone, else upload). It also times the
 * Java and NDK latch and picks the faster.
 */
ExternalProbeReport ProbeExternalColour(compose::GlesGpuDevice* device,
                                        const std::string& decoderName,
                                        const compose::ProbeClip& clip);

/**
 * Decodes `clip` (a textured stream with every reference code) through
 * `decoderName`, the SurfaceTexture and `plan`, and reports the largest
 * difference to the reference decode: luma everywhere, chroma where the
 * reference chroma is flat (3 x 3), in codes. False when it did not decode.
 */
bool CheckDecoderReproduces(compose::GlesGpuDevice* device, const std::string& decoderName,
                            const compose::ProbeDetailClip& clip, const compose::ExternalPlan& plan,
                            int streamMatrix, ColorRange streamRange, double* lumaError,
                            double* chromaError);

/**
 * The plan for streams like `track` on `decoderName`, probed on first use and
 * cached per decoder name and clip for the process. Streams without a probe
 * clip (other bit depths, untagged 10-bit) get `Upload`.
 */
ExternalProbeReport ExternalPlanFor(compose::GlesGpuDevice* device, const std::string& decoderName,
                                    const VideoTrackInfo& track);
/** Tests: forget every cached probe. */
void ResetExternalProbeCache();

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
