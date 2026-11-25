#pragma once

#include <functional>
#include <memory>
#include <string>

#include "codec/CodecTypes.h"
#include "encode/EncoderBackend.h"

namespace sherpa_onnx {
namespace video {

/**
 * Which input the compositor's output (G4) uses for one encoder candidate.
 * The rule, per encoder:
 *  - VideoToolbox: its pixel buffer pool (420v / 420f, x420 for 10-bit HEVC);
 *    the compositor renders both planes with its own matrix.
 *  - A platform MediaCodec encoder on API 26+: its input Surface (RGBA8888,
 *    the codec converts). 10-bit needs RGBA1010102, which only an encoder with
 *    a 10-bit profile and `FEATURE_HdrEditing` (API 33+) takes, or for HLG
 *    output one with `FEATURE_HlgEditing` (API 35+); any other one
 *    is refused, never handed 10-bit pixels it misreads (G0: an 8-bit-only
 *    encoder given an RGBA1010102 Surface wrote a broken 8-bit stream).
 *  - API 24-25 (no `createInputSurface` / `signalEndOfInputStream`) and the
 *    bundled FFmpeg encoders (libvpx VP9): NV12 buffers, read back from the
 *    GPU through a ring of PBOs (GLES) or a blit (Metal). 8-bit only.
 */
enum class EncoderHost { Android, Apple, Other };

struct EncoderInputQuery {
  EncoderHost host = EncoderHost::Other;
  /** Android API level (`android_get_device_api_level`); 0 elsewhere. */
  int androidApi = 0;
  /** A platform encoder (MediaCodec / VideoToolbox); false for bundled ones and fakes. */
  bool platformEncoder = false;
  std::string encoderName;
  VideoCodec codec = VideoCodec::H264;
  /** Bit depth of the output stream (8 or 10). */
  int bitDepth = 8;
  /** Highest depth the encoder's profiles promise; 0 = unknown (8). */
  int encoderMaxBitDepth = 0;
  /** `FEATURE_HdrEditing` (Android encoders, API 33+). */
  bool hdrEditing = false;
  /** `FEATURE_HlgEditing` (Android encoders, API 35+): 10-bit Surface input for HLG only. */
  bool hlgEditing = false;
  /** E25: the 10-bit output is HLG (an `hlgEditing` encoder may take it). */
  bool hlgOutput = false;
  /**
   * The Surface colour probe could not measure this encoder's RGB -> Y'CbCr
   * conversion (`SurfaceOutputPlan::trusted` false: the probe failed, the
   * conversion is not affine, or it clamps / bends saturated colours). Its
   * RGB input would be converted by whatever it does, so 8-bit output takes
   * NV12 buffers by readback, converted by our own matrix.
   */
  bool surfaceUntrusted = false;
  /**
   * A platform software encoder (Codec2 `c2.android.*`, `OMX.google.*`): its
   * input Surface hands RGBA to the codec, which converts it to Y'CbCr on the
   * CPU, frame by frame. 8-bit output takes NV12 buffers by readback instead
   * (our matrix on the GPU). On the A03 at 1080p H.264: 17.9 fps through the
   * Surface, 30.8 fps by readback (G6).
   */
  bool softwareEncoder = false;
};

struct EncoderInputChoice {
  /** Not ok: this encoder cannot make this output; the reason is in it. */
  Status status;
  EncoderInput mode = EncoderInput::Buffers;
  /** Buffers on the GPU path: the planes are read back from the GPU. */
  bool readback = true;
  std::string why;
};

/** Pure: the rule above. API levels at which the NDK has the Surface calls. */
constexpr int kEncoderSurfaceMinApi = 26;
constexpr int kEncoderSurface10BitMinApi = 33;
constexpr int kEncoderSurfaceHlgEditingMinApi = 35;
EncoderInputChoice ChooseEncoderInput(const EncoderInputQuery& query);

/** The query for a catalog provider on this device (host, API level filled in). */
EncoderInputQuery EncoderInputQueryFor(const codec::Provider& provider, VideoCodec codec,
                                       int bitDepth);

using EncoderOpener = std::function<std::unique_ptr<EncoderBackend>(const std::string&)>;

/**
 * Opens and configures one codec-selector candidate for the compositor's
 * output: the input `ChooseEncoderInput` picks is set before `Configure`, so
 * every candidate the selector tries is switched. An 8-bit candidate that
 * refuses Surface or pool input is configured for buffers instead (fed by
 * readback); a 10-bit one fails. `chosen` gets the mode in effect.
 * `track.bitDepth` is the output depth.
 */
Result<std::unique_ptr<EncoderBackend>> OpenEncoderForOutput(
    const codec::Provider& provider, const VideoTrackInfo& track, int bitrate,
    EncoderInputChoice* chosen, const EncoderOpener& open = OpenEncoderForProvider);

/** The same with an explicit query (host tests; a forced mode in device harnesses). */
Result<std::unique_ptr<EncoderBackend>> OpenEncoderForOutput(
    const std::string& providerName, const EncoderInputQuery& query,
    const VideoTrackInfo& track, int bitrate, EncoderInputChoice* chosen,
    const EncoderOpener& open = OpenEncoderForProvider);

}  // namespace video
}  // namespace sherpa_onnx
