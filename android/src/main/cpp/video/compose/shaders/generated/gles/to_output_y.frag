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

layout(location = 0) out highp float oY;
in highp vec2 vUv;

highp vec3 canvasAt(highp vec2 uv)
{
    return clamp(texture(uCanvas, uv).xyz, vec3(0.0), vec3(1.0));
}

void main()
{
    highp vec2 param = vUv;
    oY = (dot(u.m0.xyz, canvasAt(param)) * u.scale.x) + u.bias.x;
}

