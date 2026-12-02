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
 * `CAMetalLayer` (BGRA8Unorm for an SDR picture, RGBA16Float for HDR; the
 * layer's own `contentsGravity` fits them into the view), presented from the
 * command buffer with
 * `presentDrawable:atTime:` at the synchronizer's time converted to host time.
 * A `CADisplayLink` on a thread of its own feeds the `VsyncGrid`. While the app
 * is not active the presenter refuses frames (`VIDEO_TRY_AGAIN`: a dropped
 * frame, not a failure), because Metal does not run in the background.
 *
 * `layer` is a `CAMetalLayer*` the view owns and keeps alive while the
 * presenter exists; `device` must be the export platform's Metal device.
 */
Result<std::unique_ptr<PreviewPresenter>> CreateMetalLayerPresenter(
    compose::GpuDevice* device, void* layer, std::shared_ptr<VsyncGrid> vsync,
    int surfaceTransfer = 1);

/**
 * E25: the layer for `surfaceTransfer` (H.273: 18 HLG, 16 PQ, else SDR): an
 * HDR preview gets RGBA16Float drawables, `wantsExtendedDynamicRangeContent`
 * (iOS 16+) and the BT.2100 HLG / PQ colour space, so the canvas' HDR signal
 * is shown as HDR on an EDR display; SDR gets BGRA8Unorm drawables and resets
 * both. Runs on the main thread.
 */
void ConfigureMetalLayerDynamicRange(void* layer, int surfaceTransfer);

/** E25: registers the iOS preview's HDR caps (the screen's EDR headroom, recorded by the view). */
void RegisterApplePreviewHdrCaps();
/** The view records its screen's potential EDR headroom. */
void RecordPreviewEdrHeadroom(double headroom);

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
