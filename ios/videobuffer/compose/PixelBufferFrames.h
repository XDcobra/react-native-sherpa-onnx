#pragma once

// The iOS / macOS GPU input (G3): VideoToolbox pixel buffers bound for the
// renderer without a copy. Plain C++ header; the Objective-C++ stays in
// PixelBufferFrames.mm.

#include "compose/GpuDecodeSession.h"
#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * A binder for frames of a `VideoToolboxDecoder` in GPU output mode: the two
 * planes of the frame's `CVPixelBufferRef` become textures through the
 * device's `CVMetalTextureCache` (`ImportExternal`: R8 / RG8, R16 / RG16 for
 * the MSB-aligned x420 / xf20), bound with the stream's matrix and the range
 * the decoder delivered (`outputRange`). The binding's lease keeps the pixel
 * buffer and releases the two textures when it goes, which the caller does
 * once the GPU work that sampled them completed (`InFlightFrames`).
 */
FrameBinder MakePixelBufferBinder(GpuDevice* device, ColorMatrix matrix, ColorRange outputRange);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
