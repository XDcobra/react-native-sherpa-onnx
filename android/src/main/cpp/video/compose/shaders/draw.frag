#version 450
// One draw, blended premultiplied over the canvas (ONE, ONE_MINUS_SRC_ALPHA):
// sample, unpremultiply, colour stage, premultiply, border over content,
// times mask coverage and opacity. CPU reference: test/cpp/compose
// reference_renderer.cpp DrawOne.
#extension GL_GOOGLE_include_directive : require
#include "colour.glsl"
#include "draw_uniforms.glsl"

layout(binding = 2) uniform sampler2D uSource;
layout(binding = 3) uniform sampler3D uLut;

layout(location = 0) out vec4 oColor;

// Bilinear filtering by hand: four exact fetches, weights in float32, clamp to
// edge. The fixed-function filter resolves its weights in 8 bits or fewer
// (varies by GPU: Apple 8, Mali less), which at 10-bit canvas resolution shows
// as 2-3 codes on high-contrast edges. This matches the CPU reference's
// SampleBilinear on every backend.
vec4 sampleBilinear(sampler2D t, vec2 uv) {
  ivec2 size = textureSize(t, 0);
  vec2 p = uv * vec2(size) - 0.5;
  vec2 f = floor(p);
  vec2 w = p - f;
  ivec2 lo = ivec2(0);
  ivec2 hi = size - ivec2(1);
  ivec2 i0 = clamp(ivec2(f), lo, hi);
  ivec2 i1 = clamp(ivec2(f) + ivec2(1), lo, hi);
  vec4 a = texelFetch(t, ivec2(i0.x, i0.y), 0);
  vec4 b = texelFetch(t, ivec2(i1.x, i0.y), 0);
  vec4 c = texelFetch(t, ivec2(i0.x, i1.y), 0);
  vec4 d = texelFetch(t, ivec2(i1.x, i1.y), 0);
  vec4 top = a + (b - a) * w.x;
  vec4 bot = c + (d - c) * w.x;
  return top + (bot - top) * w.y;
}

float roundedBoxDistance(vec2 p, vec2 halfSize, float r) {
  vec2 q = abs(p) - halfSize + vec2(r);
  return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Box-local position of this fragment's centre: the inverse of draw.vert's
// transform, applied to the exact pixel centre (reference: CanvasToBox).
vec2 boxLocal() {
  vec2 c = vec2(gl_FragCoord.x, u.target.w > 0.5 ? u.target.y - gl_FragCoord.y : gl_FragCoord.y);
  vec2 d = c - u.box.xy;
  vec2 m = vec2(d.x * u.rot.x + d.y * u.rot.y, -d.x * u.rot.y + d.y * u.rot.x);
  return vec2(m.x * u.rot.z, m.y);
}

void main() {
  vec2 vLocal = boxLocal();
  vec2 halfSize = u.box.zw;
  int shape = int(u.mask.x + 0.5);
  float shortest = min(halfSize.x, halfSize.y);
  float r = shape == MASK_ROUNDED ? clamp(u.mask.y, 0.0, shortest)
          : shape == MASK_CIRCLE  ? shortest
                                  : 0.0;
  float feather = max(u.mask.z, 1e-6);
  float d = roundedBoxDistance(vLocal, halfSize, r);
  // MASK_NONE: the rasteriser decides (the quad is not expanded).
  float coverage = shape == MASK_NONE ? 1.0 : clamp(0.5 - d / feather, 0.0, 1.0);

  vec2 uv = u.src.xy + (vLocal / (2.0 * halfSize) + 0.5) * u.src.zw;
  vec4 s = sampleBilinear(uSource, uv);
  float a = u.border.y > 0.5 ? s.a : 1.0;
  vec3 straight = a > 0.0 ? s.rgb / a : vec3(0.0);
  vec3 rgb = applyColourStage(straight, u.stage, u.nits, u.gamut0, u.gamut1, u.gamut2,
                              u.lut, uLut);
  vec4 layer = vec4(rgb * a, a);
  if (u.border.x > 0.0) {
    float ba = clamp(0.5 - (-d - u.border.x) / feather, 0.0, 1.0) * u.borderColor.a;
    layer = vec4(u.borderColor.rgb * ba, ba) + layer * (1.0 - ba);
  }
  oColor = layer * (coverage * clamp(u.mask.w, 0.0, 1.0));
}
