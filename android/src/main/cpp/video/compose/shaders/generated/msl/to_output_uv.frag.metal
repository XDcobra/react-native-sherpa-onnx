#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct OutputUniforms
{
    float4 m0;
    float4 m1;
    float4 m2;
    float4 scale;
    float4 bias0;
    float4 chroma;
};

struct PassUniforms
{
    float4 target;
};

struct to_output_uv_fs_out
{
    float2 oUV [[color(0)]];
};

struct to_output_uv_fs_in
{
    float2 vUv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 canvasAt(thread const float2& uv, texture2d<float> uCanvas, sampler uCanvasSmplr)
{
    return fast::clamp(uCanvas.sample(uCanvasSmplr, uv).xyz, float3(0.0), float3(1.0));
}

fragment to_output_uv_fs_out to_output_uv_fs(to_output_uv_fs_in in [[stage_in]], constant OutputUniforms& u [[buffer(1)]], texture2d<float> uCanvas [[texture(2)]], sampler uCanvasSmplr [[sampler(2)]])
{
    to_output_uv_fs_out out = {};
    float2 canvasSize = u.chroma.zw;
    float2 c = (in.vUv * canvasSize) * 0.5;
    float2 l = (c - u.chroma.xy) * 2.0;
    float2 param = (l + float2(-0.5)) / canvasSize;
    float2 param_1 = (l + float2(0.5, -0.5)) / canvasSize;
    float2 param_2 = (l + float2(-0.5, 0.5)) / canvasSize;
    float2 param_3 = (l + float2(0.5)) / canvasSize;
    float3 sum = ((canvasAt(param, uCanvas, uCanvasSmplr) + canvasAt(param_1, uCanvas, uCanvasSmplr)) + canvasAt(param_2, uCanvas, uCanvasSmplr)) + canvasAt(param_3, uCanvas, uCanvasSmplr);
    sum *= 0.25;
    out.oUV = (float2(dot(u.m1.xyz, sum), dot(u.m2.xyz, sum)) * u.scale.yz) + u.bias0.yz;
    return out;
}

