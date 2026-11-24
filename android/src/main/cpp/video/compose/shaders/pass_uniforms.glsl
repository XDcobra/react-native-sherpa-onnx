// Binding 0: the render target of a full-target pass.
//   target: xy size in pixels, z y flip (+1 Metal and window surfaces, -1 GLES
//   render-to-texture so that texture row 0 is the top row), w unused.
layout(std140, binding = 0) uniform PassUniforms {
  vec4 target;
} rt;
