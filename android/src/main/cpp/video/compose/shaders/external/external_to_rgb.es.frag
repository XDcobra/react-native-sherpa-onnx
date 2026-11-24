#version 300 es
// Input stage for an Android SurfaceTexture (GL_TEXTURE_EXTERNAL_OES), written
// by hand: SPIR-V has no external samplers. Same contract as yuv_to_rgb: RGB
// in the source's own encoding, opaque, at the source's size, paired with the
// generated fullscreen vertex stage (`vUv`, (0, 0) = top-left).
//
// Two variants, chosen by a line the backend inserts after #version:
//  - default: the driver converts YUV -> RGB (samplerExternalOES). Its matrix
//    is the driver's choice (G0: BT.601 for BT.709 and BT.2020 streams on the
//    emulator), so `undo0..2` / `undoBias` re-express the driver's RGB in the
//    stream's matrix: RGB -> YCbCr with the probed driver matrix, -> RGB with
//    the stream's (identity when they agree).
//  - `#define COMPOSE_YUV_TARGET 1`: GL_EXT_YUV_target samples raw Y'CbCr and
//    `m0..m2` / `scale` / `bias` are the yuv_to_rgb uniforms.
// TODO(G3): verify the SurfaceTexture transform (y origin, 1088-row crop) on
// the phone and the YUV_target sample format of 10-bit buffers.
#ifdef COMPOSE_YUV_TARGET
#extension GL_EXT_YUV_target : require
#else
#extension GL_OES_EGL_image_external_essl3 : require
#endif
precision highp float;
precision highp int;

layout(std140) uniform ExternalUniforms {
  mat4 texTransform;  // SurfaceTexture.getTransformMatrix (column-major)
  vec4 undo0;
  vec4 undo1;
  vec4 undo2;
  vec4 undoBias;
  vec4 m0;
  vec4 m1;
  vec4 m2;
  vec4 scale;
  vec4 bias;
} u;

#ifdef COMPOSE_YUV_TARGET
uniform __samplerExternal2DY2YEXT uExternal;
#else
uniform samplerExternalOES uExternal;
#endif

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

void main() {
  // The transform maps GL texture coordinates (origin bottom-left).
  vec2 st = (u.texTransform * vec4(vUv.x, 1.0 - vUv.y, 0.0, 1.0)).xy;
#ifdef COMPOSE_YUV_TARGET
  vec3 yuv = texture(uExternal, st).xyz * u.scale.xyz + u.bias.xyz;
  vec3 rgb = vec3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
#else
  vec3 d = texture(uExternal, st).rgb;
  vec3 rgb = vec3(dot(u.undo0.xyz, d), dot(u.undo1.xyz, d), dot(u.undo2.xyz, d)) + u.undoBias.xyz;
#endif
  oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
