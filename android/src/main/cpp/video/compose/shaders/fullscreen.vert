#version 450
// A quad over the whole target (4-vertex triangle strip). vUv is the target
// position, (0, 0) at the top-left corner.
#extension GL_GOOGLE_include_directive : require
#include "pass_uniforms.glsl"

layout(location = 0) out vec2 vUv;

void main() {
  vec2 uv = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
  vUv = uv;
  gl_Position = vec4(uv.x * 2.0 - 1.0, (1.0 - uv.y * 2.0) * rt.target.z, 0.0, 1.0);
}
