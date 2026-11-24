#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform OutputUniforms
{
    highp vec4 m0;
    highp vec4 m1;
    highp vec4 m2;
    highp vec4 scale;
    highp vec4 bias;
    highp vec4 chroma;
} u;

layout(std140) uniform PassUniforms
{
    highp vec4 target;
} rt;

uniform highp sampler2D uCanvas;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

highp vec3 canvasAt(highp vec2 uv)
{
    return clamp(texture(uCanvas, uv).xyz, vec3(0.0), vec3(1.0));
}

void main()
{
    highp vec2 param = vUv;
    highp vec3 rgb = canvasAt(param);
    oColor = vec4(dot(u.m0.xyz, rgb) + u.bias.x, dot(u.m1.xyz, rgb) + u.bias.y, dot(u.m2.xyz, rgb) + u.bias.z, 1.0);
}

