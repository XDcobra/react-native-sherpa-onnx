#pragma once

#include "mix/MixSource.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

/**
 * Lets mixers decode audio files: FFmpeg (the SDK's file decoder) at the mix
 * rate, at most two channels, into a memory-mapped spool file. Called once by
 * the platform module before the first mixer is created.
 */
void InstallMixFileDecoder();

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
