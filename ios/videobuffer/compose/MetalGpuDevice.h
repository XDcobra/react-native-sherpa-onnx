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

/** A view's drawable texture as a texture + render target of the device (G6 preview). */
struct MetalDrawableTarget {
  uint32_t texture = 0;
  uint32_t target = 0;
  int width = 0;
  int height = 0;
};

/**
 * Wraps `mtlTexture` (an `id<MTLTexture>`, a `CAMetalDrawable`'s texture, of
 * `format`) as a texture and render target of `device` (a Metal device from
 * `CreateMetalGpuDevice`). Released with `ReleaseRenderTarget` and
 * `ReleaseTexture` once the frame is submitted; the command buffer keeps the
 * texture alive until it ran.
 */
Result<MetalDrawableTarget> MetalImportDrawable(GpuDevice* device, void* mtlTexture,
                                                TextureFormat format);

/**
 * Presents `drawable` (an `id<MTLDrawable>`) from the next `Submit`'s command
 * buffer, at `hostTimeSeconds` (`CACurrentMediaTime`; <= 0: as soon as
 * possible).
 */
Status MetalPresentWithNextSubmit(GpuDevice* device, void* drawable, double hostTimeSeconds);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
