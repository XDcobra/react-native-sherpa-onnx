#pragma once

#include <memory>

#include "compose/GpuDevice.h"
#include "preview/CompositorRenderer.h"
#include "preview/VsyncGrid.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * The compositor preview's output on iOS (G6): the drawables of a
 * `CAMetalLayer` (RGBA16Float, the layer's own `contentsGravity` fits them
 * into the view), presented from the command buffer with
 * `presentDrawable:atTime:` at the synchronizer's time converted to host time.
 * A `CADisplayLink` on a thread of its own feeds the `VsyncGrid`. While the app
 * is not active the presenter refuses frames (`VIDEO_TRY_AGAIN`: a dropped
 * frame, not a failure), because Metal does not run in the background.
 *
 * `layer` is a `CAMetalLayer*` the view owns and keeps alive while the
 * presenter exists; `device` must be the export platform's Metal device.
 */
Result<std::unique_ptr<PreviewPresenter>> CreateMetalLayerPresenter(
    compose::GpuDevice* device, void* layer, std::shared_ptr<VsyncGrid> vsync);

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
