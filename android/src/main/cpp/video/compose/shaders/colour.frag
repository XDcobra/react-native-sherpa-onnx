#version 450
// The colour stage alone, texture -> texture (premultiplied in and out when
// flags.x is 1). Used by the GPU tests of the stage and for LUT previews.
#extension GL_GOOGLE_include_directive : require
#include "colour.glsl"
#include "pass_uniforms.glsl"

layout(std140, binding = 1) uniform ColourUniforms {
  vec4 stage;
  vec4 nits;
  vec4 gamut0;
  vec4 gamut1;
  vec4 gamut2;
  vec4 lut;
  vec4 flags;
} u;

layout(binding = 2) uniform sampler2D uSource;
layout(binding = 3) uniform sampler3D uLut;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;

void main() {
  vec4 s = texture(uSource, vUv);
  float a = u.flags.x > 0.5 ? s.a : 1.0;
  vec3 straight = a > 0.0 ? s.rgb / a : vec3(0.0);
  vec3 rgb = applyColourStage(straight, u.stage, u.nits, u.gamut0, u.gamut1, u.gamut2,
                              u.lut, uLut);
  oColor = vec4(rgb * a, a);
}
