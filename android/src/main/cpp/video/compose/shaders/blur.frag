#version 450
// One pass of a separable Gaussian blur (E23 background), run horizontally
// and then vertically on a downsampled copy.
// The radius-to-sigma mapping and the downsample factor are `PlanBlur` (BlurPlan.h).
//   dir: xy step between taps (normalised), z sigma in taps, w radius in taps
#extension GL_GOOGLE_include_directive : require
#include "pass_uniforms.glsl"

layout(std140, binding = 1) uniform BlurUniforms {
  vec4 dir;
} u;

layout(binding = 2) uniform sampler2D uSource;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;

const int MAX_RADIUS = 32;

void main() {
  float sigma = max(u.dir.z, 1e-3);
  int radius = min(int(u.dir.w + 0.5), MAX_RADIUS);
  vec4 sum = vec4(0.0);
  float total = 0.0;
  for (int i = -MAX_RADIUS; i <= MAX_RADIUS; ++i) {
    if (abs(i) > radius) {
      continue;
    }
    float w = exp(-0.5 * float(i * i) / (sigma * sigma));
    sum += texture(uSource, vUv + u.dir.xy * float(i)) * w;
    total += w;
  }
  oColor = sum / total;
}
