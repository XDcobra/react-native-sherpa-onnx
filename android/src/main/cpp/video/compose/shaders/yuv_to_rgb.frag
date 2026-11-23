#version 450
// Input stage: Y and CbCr planes (R8 / RG8, or R16 / RG16 for 10-bit) -> RGB
// in the source's own encoding (no transfer change), opaque. The target is
// the source's size. CPU reference: ColorMath MakeYuvToRgb / EvaluateYuvToRgb,
// reference_renderer.cpp YuvToRgb.
//   m0..m2: YCbCr -> RGB rows; scale / bias: sample -> Y' 0..1, Cb / Cr
//   -0.5..0.5 (bit depth, range, plane layout such as x420 = code * 65535/64);
//   chroma: xy siting offset in chroma texels (left: 0.25, 0), zw chroma size;
//   luma: xy luma size.
#extension GL_GOOGLE_include_directive : require
#include "pass_uniforms.glsl"

layout(std140, binding = 1) uniform YuvUniforms {
  vec4 m0;
  vec4 m1;
  vec4 m2;
  vec4 scale;
  vec4 bias;
  vec4 chroma;
  vec4 luma;
} u;

layout(binding = 2) uniform sampler2D uLuma;
layout(binding = 3) uniform sampler2D uChroma;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;

void main() {
  float y = texture(uLuma, vUv).r;
  vec2 c = (vUv * u.luma.xy * 0.5 + u.chroma.xy) / u.chroma.zw;
  vec2 cbcr = texture(uChroma, c).rg;
  vec3 yuv = vec3(y, cbcr) * u.scale.xyz + u.bias.xyz;
  vec3 rgb = vec3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
  oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
