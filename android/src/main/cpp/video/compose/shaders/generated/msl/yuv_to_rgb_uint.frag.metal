#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct YuvUniforms
{
    float4 m0;
    float4 m1;
    float4 m2;
    float4 scale;
    float4 bias0;
    float4 chroma;
    float4 luma;
};

struct PassUniforms
{
    float4 target;
};

struct yuv_to_rgb_uint_fs_out
{
    float4 oColor [[color(0)]];
};

struct yuv_to_rgb_uint_fs_in
{
    float2 vUv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float sampleLuma(thread const float2& uv, constant YuvUniforms& u, texture2d<uint> uLuma, sampler uLumaSmplr)
{
    int2 size = int2(u.luma.xy);
    int2 p = clamp(int2(floor(uv * u.luma.xy)), int2(0), size - int2(1));
    return float(uLuma.read(uint2(p), 0).x) / 65535.0;
}

static inline __attribute__((always_inline))
float2 chromaAt(thread int2& p, constant YuvUniforms& u, texture2d<uint> uChroma, sampler uChromaSmplr)
{
    p = clamp(p, int2(0), int2(u.chroma.zw) - int2(1));
    return float2(uChroma.read(uint2(p), 0).xy) / float2(65535.0);
}

static inline __attribute__((always_inline))
float2 sampleChroma(thread const float2& uv, constant YuvUniforms& u, texture2d<uint> uChroma, sampler uChromaSmplr)
{
    float2 t = (uv * u.chroma.zw) - float2(0.5);
    float2 f = floor(t);
    float2 w = t - f;
    int2 i = int2(f);
    int2 param = i;
    float2 _110 = chromaAt(param, u, uChroma, uChromaSmplr);
    int2 param_1 = i + int2(1, 0);
    float2 _115 = chromaAt(param_1, u, uChroma, uChromaSmplr);
    float2 top = mix(_110, _115, float2(w.x));
    int2 param_2 = i + int2(0, 1);
    float2 _126 = chromaAt(param_2, u, uChroma, uChromaSmplr);
    int2 param_3 = i + int2(1);
    float2 _131 = chromaAt(param_3, u, uChroma, uChromaSmplr);
    float2 bottom = mix(_126, _131, float2(w.x));
    return mix(top, bottom, float2(w.y));
}

fragment yuv_to_rgb_uint_fs_out yuv_to_rgb_uint_fs(yuv_to_rgb_uint_fs_in in [[stage_in]], constant YuvUniforms& u [[buffer(1)]], texture2d<uint> uLuma [[texture(2)]], texture2d<uint> uChroma [[texture(3)]], sampler uLumaSmplr [[sampler(2)]], sampler uChromaSmplr [[sampler(3)]])
{
    yuv_to_rgb_uint_fs_out out = {};
    float2 param = in.vUv;
    float y = sampleLuma(param, u, uLuma, uLumaSmplr);
    float2 c = (((in.vUv * u.luma.xy) * 0.5) + u.chroma.xy) / u.chroma.zw;
    float2 param_1 = c;
    float2 cbcr = sampleChroma(param_1, u, uChroma, uChromaSmplr);
    float3 yuv = (float3(y, cbcr) * u.scale.xyz) + u.bias0.xyz;
    float3 rgb = float3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
    out.oColor = float4(fast::clamp(rgb, float3(0.0), float3(1.0)), 1.0);
    return out;
}

