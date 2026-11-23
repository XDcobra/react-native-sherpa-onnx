#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct BlurUniforms
{
    float4 dir;
};

struct PassUniforms
{
    float4 target;
};

struct blur_fs_out
{
    float4 oColor [[color(0)]];
};

struct blur_fs_in
{
    float2 vUv [[user(locn0)]];
};

fragment blur_fs_out blur_fs(blur_fs_in in [[stage_in]], constant BlurUniforms& u [[buffer(1)]], texture2d<float> uSource [[texture(2)]], sampler uSourceSmplr [[sampler(2)]])
{
    blur_fs_out out = {};
    float sigma = fast::max(u.dir.z, 0.001000000047497451305389404296875);
    int radius = min(int(u.dir.w + 0.5), 32);
    float4 sum = float4(0.0);
    float total = 0.0;
    for (int i = -32; i <= 32; i++)
    {
        if (abs(i) > radius)
        {
            continue;
        }
        float w = exp(((-0.5) * float(i * i)) / (sigma * sigma));
        sum += (uSource.sample(uSourceSmplr, (in.vUv + (u.dir.xy * float(i)))) * w);
        total += w;
    }
    out.oColor = sum / float4(total);
    return out;
}

