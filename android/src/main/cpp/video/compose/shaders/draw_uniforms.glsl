// Binding 1: one draw (compose/ShaderUniforms.h DrawUniforms, std140).
//   target: xy canvas size, z y flip of the vertex stage, w 1 when
//           gl_FragCoord.y runs bottom-up in canvas rows (a GLES window
//           surface), 0 when it is the canvas row (Metal, GLES render to texture)
//   box:    xy centre, zw half size (canvas pixels)
//   rot:    x cos, y sin (clockwise, y down), z mirror (-1 mirrored), w quad
//           expansion in pixels for anti-aliased masks
//   src:    xy origin, zw size of the source rect, normalised to the texture
//   mask:   x shape (MASK_*), y corner radius, z feather, w opacity
//   borderColor: straight RGBA, encoded for the output
//   border: x width, y alpha mode (0 opaque, 1 premultiplied)
//   stage / nits / gamut0..2 / lut: the colour stage (colour.glsl)
layout(std140, binding = 1) uniform DrawUniforms {
  vec4 target;
  vec4 box;
  vec4 rot;
  vec4 src;
  vec4 mask;
  vec4 borderColor;
  vec4 border;
  vec4 stage;
  vec4 nits;
  vec4 gamut0;
  vec4 gamut1;
  vec4 gamut2;
  vec4 lut;
} u;

const int MASK_NONE = 0;
const int MASK_RECT = 1;
const int MASK_ROUNDED = 2;
const int MASK_CIRCLE = 3;
