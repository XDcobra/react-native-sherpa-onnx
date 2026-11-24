#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform YuvUniforms
{
    highp vec4 m0;
    highp vec4 m1;
    highp vec4 m2;
    highp vec4 scale;
    highp vec4 bias;
    highp vec4 chroma;
    highp vec4 luma;
} u;

layout(std140) uniform PassUniforms
{
    highp vec4 target;
} rt;

uniform highp sampler2D uLuma;
uniform highp sampler2D uChroma;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

highp float sampleLuma(highp vec2 uv)
{
    return texture(uLuma, uv).x;
}

highp vec2 sampleChroma(highp vec2 uv)
{
    return texture(uChroma, uv).xy;
}

void main()
{
    highp vec2 param = vUv;
    highp float y = sampleLuma(param);
    highp vec2 c = (((vUv * u.luma.xy) * 0.5) + u.chroma.xy) / u.chroma.zw;
    highp vec2 param_1 = c;
    highp vec2 cbcr = sampleChroma(param_1);
    highp vec3 yuv = (vec3(y, cbcr) * u.scale.xyz) + u.bias.xyz;
    highp vec3 rgb = vec3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
    oColor = vec4(clamp(rgb, vec3(0.0), vec3(1.0)), 1.0);
}

