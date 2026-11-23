#version 450
// One draw's box: centre, half size, clockwise rotation, mirror in the box's
// own frame. vLocal is the box-local position in canvas pixels (unmirrored).
#extension GL_GOOGLE_include_directive : require
#include "draw_uniforms.glsl"

layout(location = 0) out vec2 vLocal;

void main() {
  vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1)) * 2.0 - 1.0;
  vec2 local = corner * (u.box.zw + vec2(u.rot.w));
  vLocal = local;
  vec2 m = vec2(local.x * u.rot.z, local.y);
  vec2 p = u.box.xy + vec2(m.x * u.rot.x - m.y * u.rot.y, m.x * u.rot.y + m.y * u.rot.x);
  gl_Position = vec4(p.x / u.target.x * 2.0 - 1.0,
                     (1.0 - p.y / u.target.y * 2.0) * u.target.z, 0.0, 1.0);
}
