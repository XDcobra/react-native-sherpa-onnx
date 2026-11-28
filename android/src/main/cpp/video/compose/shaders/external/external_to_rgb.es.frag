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
// `texTransform` carries the SurfaceTexture's y origin and crop (a pure y flip
// on the devices probed); `ExternalColour.cpp` derives `scale` / `bias` from
// how a device's YUV_target samples are normalised (8- or 10-bit precision).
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
  vec4 chroma;  // Cb/Cr sample shift (xy, vUv units; 0 = none), largest vUv (zw)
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
  // The driver reconstructs chroma at its own siting; Cb / Cr are sampled
  // where that lands on the stream's (the probed shift, 0 when unmeasured).
  vec2 cuv = min(vUv + u.chroma.xy, u.chroma.zw);
  vec2 cst = (u.texTransform * vec4(cuv.x, 1.0 - cuv.y, 0.0, 1.0)).xy;
#ifdef COMPOSE_YUV_TARGET
  vec3 yuv = vec3(texture(uExternal, st).x, texture(uExternal, cst).yz) * u.scale.xyz + u.bias.xyz;
  vec3 rgb = vec3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
#else
  vec3 d = texture(uExternal, st).rgb;
  vec3 rgb;
  if (u.chroma.x != 0.0 || u.chroma.y != 0.0) {
    // undo0..2 / undoBias: driver RGB -> codes; m0..m2 / bias: codes -> RGB.
    vec3 dc = texture(uExternal, cst).rgb;
    float y = dot(u.undo0.xyz, d) + u.undoBias.x;
    vec2 c = vec2(dot(u.undo1.xyz, dc), dot(u.undo2.xyz, dc)) + u.undoBias.yz;
    vec3 code = vec3(y, c);
    rgb = vec3(dot(u.m0.xyz, code), dot(u.m1.xyz, code), dot(u.m2.xyz, code)) + u.bias.xyz;
  } else {
    rgb = vec3(dot(u.undo0.xyz, d), dot(u.undo1.xyz, d), dot(u.undo2.xyz, d)) + u.undoBias.xyz;
  }
#endif
  oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
