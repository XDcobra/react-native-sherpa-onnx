#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform BlurUniforms
{
    highp vec4 dir;
} u;

layout(std140) uniform PassUniforms
{
    highp vec4 target;
} rt;

uniform highp sampler2D uSource;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

void main()
{
    highp float sigma = max(u.dir.z, 0.001000000047497451305389404296875);
    int radius = min(int(u.dir.w + 0.5), 32);
    highp vec4 sum = vec4(0.0);
    highp float total = 0.0;
    for (int i = -32; i <= 32; i++)
    {
        if (abs(i) > radius)
        {
            continue;
        }
        highp float w = exp(((-0.5) * float(i * i)) / (sigma * sigma));
        sum += (texture(uSource, vUv + (u.dir.xy * float(i))) * w);
        total += w;
    }
    oColor = sum / vec4(total);
}

