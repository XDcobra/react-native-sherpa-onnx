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

uniform highp usampler2D uLuma;
uniform highp usampler2D uChroma;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

highp float sampleLuma(highp vec2 uv)
{
    ivec2 size = ivec2(u.luma.xy);
    ivec2 p = clamp(ivec2(floor(uv * u.luma.xy)), ivec2(0), size - ivec2(1));
    return float(texelFetch(uLuma, p, 0).x) / 65535.0;
}

highp vec2 chromaAt(inout ivec2 p)
{
    p = clamp(p, ivec2(0), ivec2(u.chroma.zw) - ivec2(1));
    return vec2(texelFetch(uChroma, p, 0).xy) / vec2(65535.0);
}

highp vec2 sampleChroma(highp vec2 uv)
{
    highp vec2 t = (uv * u.chroma.zw) - vec2(0.5);
    highp vec2 f = floor(t);
    highp vec2 w = t - f;
    ivec2 i = ivec2(f);
    ivec2 param = i;
    highp vec2 _110 = chromaAt(param);
    ivec2 param_1 = i + ivec2(1, 0);
    highp vec2 _115 = chromaAt(param_1);
    highp vec2 top = mix(_110, _115, vec2(w.x));
    ivec2 param_2 = i + ivec2(0, 1);
    highp vec2 _126 = chromaAt(param_2);
    ivec2 param_3 = i + ivec2(1);
    highp vec2 _131 = chromaAt(param_3);
    highp vec2 bottom = mix(_126, _131, vec2(w.x));
    return mix(top, bottom, vec2(w.y));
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

