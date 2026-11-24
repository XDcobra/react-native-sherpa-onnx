#version 450
// Input stage: Y and CbCr planes (R8 / RG8, or R16 / RG16 for 10-bit) -> RGB
// in the source's own encoding (no transfer change), opaque. The target is
// the source's size. CPU reference: ColorMath MakeYuvToRgb / EvaluateYuvToRgb,
// reference_renderer.cpp YuvToRgb.
//   m0..m2: YCbCr -> RGB rows; scale / bias: sample -> Y' 0..1, Cb / Cr
//   -0.5..0.5 (bit depth, range, plane layout such as x420 = code * 65535/64);
//   chroma: xy siting offset in chroma texels (left: 0.25, 0), zw chroma size;
//   luma: xy luma size.
// Built twice: the default samples normalised textures; PLANES_UINT reads
// R16UI / RG16UI planes (GLES without EXT_texture_norm16) with texelFetch and
// filters the chroma here, as the hardware would (texel centres at i + 0.5,
// clamp to edge). Both give the same sample values: integer / 65535.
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

#if defined(PLANES_UINT)
layout(binding = 2) uniform usampler2D uLuma;
layout(binding = 3) uniform usampler2D uChroma;

float sampleLuma(vec2 uv) {
  ivec2 size = ivec2(u.luma.xy);
  ivec2 p = clamp(ivec2(floor(uv * u.luma.xy)), ivec2(0), size - 1);
  return float(texelFetch(uLuma, p, 0).r) / 65535.0;
}

vec2 chromaAt(ivec2 p) {
  p = clamp(p, ivec2(0), ivec2(u.chroma.zw) - 1);
  return vec2(texelFetch(uChroma, p, 0).rg) / 65535.0;
}

vec2 sampleChroma(vec2 uv) {
  vec2 t = uv * u.chroma.zw - 0.5;
  vec2 f = floor(t);
  vec2 w = t - f;
  ivec2 i = ivec2(f);
  vec2 top = mix(chromaAt(i), chromaAt(i + ivec2(1, 0)), w.x);
  vec2 bottom = mix(chromaAt(i + ivec2(0, 1)), chromaAt(i + ivec2(1, 1)), w.x);
  return mix(top, bottom, w.y);
}
#else
layout(binding = 2) uniform sampler2D uLuma;
layout(binding = 3) uniform sampler2D uChroma;

float sampleLuma(vec2 uv) { return texture(uLuma, uv).r; }
vec2 sampleChroma(vec2 uv) { return texture(uChroma, uv).rg; }
#endif

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;

void main() {
  float y = sampleLuma(vUv);
  vec2 c = (vUv * u.luma.xy * 0.5 + u.chroma.xy) / u.chroma.zw;
  vec2 cbcr = sampleChroma(c);
  vec3 yuv = vec3(y, cbcr) * u.scale.xyz + u.bias.xyz;
  vec3 rgb = vec3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
  oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
