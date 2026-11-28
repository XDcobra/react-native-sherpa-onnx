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
layout(location = 0) out highp vec2 oUV;

highp vec3 canvasAt(highp vec2 uv)
{
    return clamp(texture(uCanvas, uv).xyz, vec3(0.0), vec3(1.0));
}

void main()
{
    highp vec2 canvasSize = u.chroma.zw;
    highp vec2 c = (vUv * canvasSize) * 0.5;
    highp vec2 l = (c - u.chroma.xy) * 2.0;
    highp vec2 param = (l + vec2(-0.5)) / canvasSize;
    highp vec2 param_1 = (l + vec2(0.5, -0.5)) / canvasSize;
    highp vec2 param_2 = (l + vec2(-0.5, 0.5)) / canvasSize;
    highp vec2 param_3 = (l + vec2(0.5)) / canvasSize;
    highp vec3 sum = ((canvasAt(param) + canvasAt(param_1)) + canvasAt(param_2)) + canvasAt(param_3);
    sum *= 0.25;
    oUV = (vec2(dot(u.m1.xyz, sum), dot(u.m2.xyz, sum)) * u.scale.yz) + u.bias.yz;
}

