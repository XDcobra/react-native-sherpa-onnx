#version 450
// The colour stage alone, texture -> texture (premultiplied in and out when
// flags.x is 1). Used by the GPU tests of the stage and for LUT previews.
#extension GL_GOOGLE_include_directive : require
#include "colour.glsl"
#include "pass_uniforms.glsl"

layout(std140, binding = 1) uniform ColourUniforms {
  ColourStage colour;
  vec4 flags;
} u;

layout(binding = 2) uniform sampler2D uSource;
layout(binding = 3) uniform sampler3D uLut;
layout(binding = 4) uniform sampler2D uLut1d;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;

void main() {
  vec4 s = texture(uSource, vUv);
  float a = u.flags.x > 0.5 ? s.a : 1.0;
  vec3 straight = a > 0.0 ? s.rgb / a : vec3(0.0);
  vec3 rgb = applyColourStage(straight, u.colour, uLut, uLut1d);
  oColor = vec4(rgb * a, a);
}
