#pragma once

#include "VideoTypes.h"
#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Render-target format of the canvas (and of a source's intermediate RGB) for
 * an output bit depth:
 *  - 8-bit output: RGBA8;
 *  - 10-bit output on Metal: RGBA16Float (always renderable);
 *  - 10-bit output on GLES: RGBA16F when it is renderable (ES 3.2, or ES 3.0
 *    with `EXT_color_buffer_half_float` / `EXT_color_buffer_float`), else
 *    RGB10_A2. The canvas is opaque, so RGB10_A2's 2-bit alpha loses nothing;
 *    per-draw sources keep their own alpha in RGBA8 / RGBA16F textures.
 */
TextureFormat SelectCanvasFormat(const GpuCaps& caps, int outputBitDepth);

/** True when RGBA16F can be a render target on this device. */
bool HalfFloatRenderable(const GpuCaps& caps);

/**
 * Texture formats for the planes of a YUV 4:2:0 source of `bitDepth`: R8 / RG8
 * for 8-bit, R16 / RG16 for 10-bit (Metal, or GLES with
 * `EXT_texture_norm16`). GLES without norm16 takes the same 16-bit samples as
 * R16Uint / Rg16Uint, read by `yuv_to_rgb_uint` (texelFetch, chroma filtered
 * in the shader). Other bit depths fail with `VIDEO_CODEC_UNSUPPORTED`.
 */
Status SelectPlaneFormats(const GpuCaps& caps, int bitDepth, TextureFormat* luma,
                          TextureFormat* chroma);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
