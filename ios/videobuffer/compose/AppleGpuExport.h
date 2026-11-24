#pragma once
// The GPU export's platform on Apple (G5): Metal, VideoToolbox pixel buffers
// in and out. Plain C++ header; the Objective-C++ stays in AppleGpuExport.mm.

#include "compose/GpuExportPlatform.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Registers the Apple platform for `CreateGpuExportPlatform`: a Metal device
 * per export; VideoToolbox decoders (`vt.*`) in their GPU output mode (IOSurface
 * pixel buffers through the texture cache), every other decoder (FFmpeg, test
 * fakes) through the plane upload; VideoToolbox encoders in pool mode
 * (`PixelBufferSink`), every other one by readback.
 */
void RegisterAppleGpuExportPlatform();

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
