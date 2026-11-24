#pragma once

namespace sherpa_onnx {
namespace video {
namespace peaks {

/**
 * Lets peaks read audio files: the SDK's FFmpeg file decoder at the source's
 * own rate, at most two channels, streamed (no spool file, no whole-file
 * buffer). Called once by the platform module before the first computation.
 */
void InstallPeaksFileDecoder();

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
