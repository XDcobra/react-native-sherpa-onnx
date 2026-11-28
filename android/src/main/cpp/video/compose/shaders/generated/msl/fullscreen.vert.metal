#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct PassUniforms
{
    float4 target;
};

struct fullscreen_vs_out
{
    float2 vUv [[user(locn0)]];
    float4 gl_Position [[position]];
};

vertex fullscreen_vs_out fullscreen_vs(constant PassUniforms& rt [[buffer(0)]], uint gl_VertexIndex [[vertex_id]])
{
    fullscreen_vs_out out = {};
    float2 uv = float2(float(int(gl_VertexIndex) & 1), float((int(gl_VertexIndex) >> 1) & 1));
    out.vUv = uv;
    out.gl_Position = float4((uv.x * 2.0) - 1.0, (1.0 - (uv.y * 2.0)) * rt.target.z, 0.0, 1.0);
    return out;
}

