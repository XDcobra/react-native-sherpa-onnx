#pragma once

// The compositor's GpuDevice on Metal (iOS, and the macOS host where the
// golden tests run on the real GPU). Plain C++ header: the Objective-C++ stays
// in MetalGpuDevice.mm.

#include <memory>

#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Creates the Metal device: the system default `MTLDevice`, one command queue
 * and a `CVMetalTextureCache` for decoder / encoder pixel buffers
 * (`ImportExternal` with a `CVPixelBufferRef`). `VIDEO_GPU_UNAVAILABLE` when
 * there is no Metal device.
 *
 * Submissions are command buffers; a fence completes in the command buffer's
 * completion handler. Imported pixel buffer textures stay alive until every
 * command buffer that sampled them completed.
 */
Result<std::unique_ptr<GpuDevice>> CreateMetalGpuDevice();

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
