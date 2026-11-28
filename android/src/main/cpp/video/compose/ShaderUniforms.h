#pragma once

#include <cstddef>

#include "compose/ColorMath.h"
#include "compose/ColorStage.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The std140 uniform blocks of compose/shaders, as C++ structs. Every member
 * is a vec4, so std140 and C++ agree on the layout; a host test checks the
 * offsets against the SPIRV-Cross reflection in shaders/generated/layout.txt.
 * Bindings: 0 = PassUniforms (full-target vertex stage), 1 = the program's
 * block, 2.. = its textures (layout.txt lists them).
 */

struct PassUniforms {
  float target[4];
};

/** The colour stage part of DrawUniforms / ColourUniforms (colour.glsl `ColourStage`). */
struct ColourStageUniforms {
  float stage[4];
  float nits[4];
  float eetf[4];
  float eetf709[4];
  float gamut0[4];
  float gamut1[4];
  float gamut2[4];
  float sdr0[4];
  float sdr1[4];
  float sdr2[4];
  float modes[4];
  float lut[4];
  float lutMin3[4];
  float lutMax3[4];
  float lutMin1[4];
  float lutMax1[4];
};

/** `stage.w` flag bits of the colour stage (colour.glsl). */
inline constexpr int kStageToneMap = 1;
inline constexpr int kStageToneMap709 = 2;
inline constexpr int kStageLiftBack = 4;

/** The EETF as the shader takes it: (source black PQ, span, maxLum, KS). */
void PackEetf(const EetfParams& p, float* out);

struct DrawUniforms {
  float target[4];
  float box[4];
  float rot[4];
  float src[4];
  float mask[4];
  float borderColor[4];
  float border[4];
  ColourStageUniforms colour;
};

struct YuvUniforms {
  float m0[4];
  float m1[4];
  float m2[4];
  float scale[4];
  float bias[4];
  float chroma[4];
  float luma[4];
};

struct OutputUniforms {
  float m0[4];
  float m1[4];
  float m2[4];
  float scale[4];
  float bias[4];
  float chroma[4];
};

struct ColourUniforms {
  ColourStageUniforms colour;
  float flags[4];
};

struct BlurUniforms {
  float dir[4];
};

/** The hand-written GLES external stage (`external/external_to_rgb.es.frag`). */
struct ExternalUniforms {
  /** SurfaceTexture.getTransformMatrix, column-major. */
  float texTransform[16];
  float undo0[4];
  float undo1[4];
  float undo2[4];
  float undoBias[4];
  float m0[4];
  float m1[4];
  float m2[4];
  float scale[4];
  float bias[4];
  /**
   * YUV_target: where Cb / Cr are sampled relative to Y, in `vUv` units (xy),
   * and the largest `vUv` they are sampled at (zw: the driver's last chroma
   * sample, so a shift never reads the buffer's padding beyond the crop).
   */
  float chroma[4];
};

/** Shader codes of the mask shapes (MASK_* in draw_uniforms.glsl). */
int MaskCode(MaskShape shape);

/**
 * `flipY`: true for a GLES render-to-texture target (texture row 0 is NDC
 * -1), false for Metal and for window surfaces.
 */
PassUniforms PackPass(int width, int height, bool flipY);

ColourStageUniforms PackColourStage(const ColorStageDesc& stage);

/**
 * One draw on a canvas of `canvasWidth` x `canvasHeight`. The source rect is
 * normalised by the source size; anti-aliased masks expand the quad by their
 * feather so the soft edge is rasterised. `fragmentYUp`: gl_FragCoord.y runs
 * bottom-up in canvas rows (a GLES window surface, G6); false for every
 * render-to-texture target and for Metal.
 */
DrawUniforms PackDraw(const Draw& draw, int canvasWidth, int canvasHeight, bool flipY,
                      bool fragmentYUp = false);

YuvUniforms PackYuvToRgb(const YuvToRgbParams& params, int lumaWidth, int lumaHeight);

/** Y / UV planes of a `canvasWidth` x `canvasHeight` canvas. */
OutputUniforms PackToOutput(const RgbToYuvParams& params, int canvasWidth,
                            int canvasHeight);

/**
 * RGBA output; `compensation` and `bias` pre-correct a probed codec
 * conversion (G4: `rgb' = compensation * rgb + bias`).
 */
OutputUniforms PackToOutputRgba(const Mat3& compensation, const Vec3& bias = {0, 0, 0});

/**
 * External stage, driver-converted variant: `undo` / `undoBias` re-express the
 * driver's RGB in the stream's matrix (identity when they agree; G3 probes the
 * driver's matrix per decoder). `transform` is the SurfaceTexture matrix.
 */
ExternalUniforms PackExternal(const float transform[16], const Mat3& undo, const Vec3& undoBias);

/**
 * External stage with `GL_EXT_YUV_target`: raw Y'CbCr through `params`. Its
 * `chromaOffset` (chroma texels) is the probed shift of the driver's chroma
 * reconstruction (`FitChromaPhase`); `width` / `height` are the frame's.
 */
ExternalUniforms PackExternalYuv(const float transform[16], const YuvToRgbParams& params,
                                 int width = 0, int height = 0);

/**
 * External stage, driver-converted, with a probed chroma shift (luma px):
 * `undo0..2` / `undoBias` carry `toCodes` (driver RGB -> codes), `m0..m2` /
 * `bias` the stream's decode (codes -> RGB). The shader reads Y' at the pixel
 * and Cb / Cr at the shifted position. A zero shift packs `PackExternal` with
 * `stream * toCodes` (one sample, as before).
 */
ExternalUniforms PackExternalShifted(const float transform[16], const AffineMap& toCodes,
                                     const AffineMap& stream, double shiftX, double shiftY,
                                     int width, int height);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
