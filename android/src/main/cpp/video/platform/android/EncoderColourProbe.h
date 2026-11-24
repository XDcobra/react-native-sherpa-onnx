#pragma once

#ifdef __ANDROID__

#include <string>
#include <vector>

#include "compose/EncoderColour.h"
#include "platform/android/GlesGpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/** What one encoder's colour probe found. */
struct EncoderProbeReport {
  Status status;
  std::string encoder;
  std::string decoder;
  EncoderCompensation plan;
  /** Measured codes per patch (`EncoderProbePatches` order). */
  std::vector<Vec3> codes;
  /** The colour aspects the codec's output format reports. */
  int outStandard = 0;
  int outTransfer = 0;
  int outRange = 0;
  bool configByFlush = false;
  double ms = 0;
  /** One `ENCPROBE` line for logs and the device reports. */
  std::string Line() const;
};

/**
 * Measures a Surface encoder's RGB -> Y'CbCr conversion (G4): one frame of
 * `EncoderProbePatches` through the real path (RGBA8 texture -> `to_output`
 * RGBA -> the encoder's input Surface), flushed, decoded to codes on the CPU
 * with `decoderName` (a software decoder returns the stream's codes as they
 * are; empty = the Google one of the codec, `c2.android.*` or, before API 29,
 * `OMX.google.*`), and planned against `declared`.
 * Cached for the process per encoder x codec x declared matrix / range / depth
 * (a codec may follow the colour keys).
 */
EncoderProbeReport ProbeSurfaceEncoder(GlesGpuDevice* device, const std::string& encoderName,
                                       VideoCodec codec, const OutputColor& declared,
                                       const std::string& decoderName = "");

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
