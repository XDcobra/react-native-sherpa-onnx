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

struct yuv_to_rgb_fs_out
{
    float4 oColor [[color(0)]];
};

struct yuv_to_rgb_fs_in
{
    float2 vUv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float sampleLuma(thread const float2& uv, texture2d<float> uLuma, sampler uLumaSmplr)
{
    return uLuma.sample(uLumaSmplr, uv).x;
}

static inline __attribute__((always_inline))
float2 sampleChroma(thread const float2& uv, texture2d<float> uChroma, sampler uChromaSmplr)
{
    return uChroma.sample(uChromaSmplr, uv).xy;
}

fragment yuv_to_rgb_fs_out yuv_to_rgb_fs(yuv_to_rgb_fs_in in [[stage_in]], constant YuvUniforms& u [[buffer(1)]], texture2d<float> uLuma [[texture(2)]], texture2d<float> uChroma [[texture(3)]], sampler uLumaSmplr [[sampler(2)]], sampler uChromaSmplr [[sampler(3)]])
{
    yuv_to_rgb_fs_out out = {};
    float2 param = in.vUv;
    float y = sampleLuma(param, uLuma, uLumaSmplr);
    float2 c = (((in.vUv * u.luma.xy) * 0.5) + u.chroma.xy) / u.chroma.zw;
    float2 param_1 = c;
    float2 cbcr = sampleChroma(param_1, uChroma, uChromaSmplr);
    float3 yuv = (float3(y, cbcr) * u.scale.xyz) + u.bias0.xyz;
    float3 rgb = float3(dot(u.m0.xyz, yuv), dot(u.m1.xyz, yuv), dot(u.m2.xyz, yuv));
    out.oColor = float4(fast::clamp(rgb, float3(0.0), float3(1.0)), 1.0);
    return out;
}

