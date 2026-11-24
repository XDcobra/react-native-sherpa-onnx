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

struct to_output_rgba_fs_out
{
    float4 oColor [[color(0)]];
};

struct to_output_rgba_fs_in
{
    float2 vUv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 canvasAt(thread const float2& uv, texture2d<float> uCanvas, sampler uCanvasSmplr)
{
    return fast::clamp(uCanvas.sample(uCanvasSmplr, uv).xyz, float3(0.0), float3(1.0));
}

fragment to_output_rgba_fs_out to_output_rgba_fs(to_output_rgba_fs_in in [[stage_in]], constant OutputUniforms& u [[buffer(1)]], texture2d<float> uCanvas [[texture(2)]], sampler uCanvasSmplr [[sampler(2)]])
{
    to_output_rgba_fs_out out = {};
    float2 param = in.vUv;
    float3 rgb = canvasAt(param, uCanvas, uCanvasSmplr);
    out.oColor = float4(dot(u.m0.xyz, rgb) + u.bias0.x, dot(u.m1.xyz, rgb) + u.bias0.y, dot(u.m2.xyz, rgb) + u.bias0.z, 1.0);
    return out;
}

