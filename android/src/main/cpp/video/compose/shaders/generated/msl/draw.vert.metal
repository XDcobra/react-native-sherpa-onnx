#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct DrawUniforms
{
    float4 target;
    float4 box;
    float4 rot;
    float4 src;
    float4 mask;
    float4 borderColor;
    float4 border;
    float4 stage;
    float4 nits;
    float4 gamut0;
    float4 gamut1;
    float4 gamut2;
    float4 lut;
};

struct draw_vs_out
{
    float2 vLocal [[user(locn0)]];
    float4 gl_Position [[position]];
};

vertex draw_vs_out draw_vs(constant DrawUniforms& u [[buffer(1)]], uint gl_VertexIndex [[vertex_id]])
{
    draw_vs_out out = {};
    float2 corner = (float2(float(int(gl_VertexIndex) & 1), float((int(gl_VertexIndex) >> 1) & 1)) * 2.0) - float2(1.0);
    float2 local = corner * (u.box.zw + float2(u.rot.w));
    out.vLocal = local;
    float2 m = float2(local.x * u.rot.z, local.y);
    float2 p = u.box.xy + float2((m.x * u.rot.x) - (m.y * u.rot.y), (m.x * u.rot.y) + (m.y * u.rot.x));
    out.gl_Position = float4(((p.x / u.target.x) * 2.0) - 1.0, (1.0 - ((p.y / u.target.y) * 2.0)) * u.target.z, 0.0, 1.0);
    return out;
}

