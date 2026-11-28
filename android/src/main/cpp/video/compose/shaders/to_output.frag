#version 450
// Canvas -> encoder / display format. Built three times:
//   PLANE_Y:    Y plane (R8, or R16 holding MSB-aligned 10-bit codes)
//   PLANE_UV:   CbCr plane at half size; chroma texel (j, k) averages four
//               bilinear taps around the luma position it is sited at (left
//               siting: [1 2 1] / 4 around column 2j, rows 2k and 2k + 1)
//   PLANE_RGBA: RGBA for a Surface / pool where the codec converts; m0..m2
//               and bias.xyz then pre-compensate a probed codec conversion,
//               rgb' = m * rgb + bias (identity and 0 by default)
// CPU reference: ColorMath MakeRgbToYuv, reference_renderer.cpp ToOutput.
//   m0..m2: RGB -> YCbCr rows; scale / bias: -> target samples;
//   chroma: xy siting offset in chroma texels, zw canvas size.
#extension GL_GOOGLE_include_directive : require
#include "pass_uniforms.glsl"

layout(std140, binding = 1) uniform OutputUniforms {
  vec4 m0;
  vec4 m1;
  vec4 m2;
  vec4 scale;
  vec4 bias;
  vec4 chroma;
} u;

layout(binding = 2) uniform sampler2D uCanvas;

layout(location = 0) in vec2 vUv;

vec3 canvasAt(vec2 uv) { return clamp(texture(uCanvas, uv).rgb, 0.0, 1.0); }

#if defined(PLANE_Y)
layout(location = 0) out float oY;
void main() {
  oY = dot(u.m0.xyz, canvasAt(vUv)) * u.scale.x + u.bias.x;
}
#elif defined(PLANE_UV)
layout(location = 0) out vec2 oUV;
void main() {
  vec2 canvasSize = u.chroma.zw;
  vec2 c = vUv * canvasSize * 0.5;
  vec2 l = 2.0 * (c - u.chroma.xy);
  vec3 sum = canvasAt((l + vec2(-0.5, -0.5)) / canvasSize) +
             canvasAt((l + vec2(0.5, -0.5)) / canvasSize) +
             canvasAt((l + vec2(-0.5, 0.5)) / canvasSize) +
             canvasAt((l + vec2(0.5, 0.5)) / canvasSize);
  sum *= 0.25;
  oUV = vec2(dot(u.m1.xyz, sum), dot(u.m2.xyz, sum)) * u.scale.yz + u.bias.yz;
}
#else
layout(location = 0) out vec4 oColor;
void main() {
  vec3 rgb = canvasAt(vUv);
  oColor = vec4(dot(u.m0.xyz, rgb) + u.bias.x, dot(u.m1.xyz, rgb) + u.bias.y,
                dot(u.m2.xyz, rgb) + u.bias.z, 1.0);
}
#endif
