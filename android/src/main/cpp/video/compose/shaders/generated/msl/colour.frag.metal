#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct ColourUniforms
{
    float4 stage;
    float4 nits;
    float4 gamut0;
    float4 gamut1;
    float4 gamut2;
    float4 lut;
    float4 flags;
};

struct PassUniforms
{
    float4 target;
};

struct colour_fs_out
{
    float4 oColor [[color(0)]];
};

struct colour_fs_in
{
    float2 vUv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float bt1886Eotf(thread const float& v)
{
    return powr(fast::max(v, 0.0), 2.400000095367431640625);
}

static inline __attribute__((always_inline))
float srgbEotf(thread float& v)
{
    v = fast::max(v, 0.0);
    float _103;
    if (v <= 0.040449999272823333740234375)
    {
        _103 = v / 12.9200000762939453125;
    }
    else
    {
        _103 = powr((v + 0.054999999701976776123046875) / 1.05499994754791259765625, 2.400000095367431640625);
    }
    return _103;
}

static inline __attribute__((always_inline))
float pqEotf(thread const float& e)
{
    float p = powr(fast::clamp(e, 0.0, 1.0), 0.0126833133399486541748046875);
    return powr(fast::max(p - 0.8359375, 0.0) / (18.8515625 - (18.6875 * p)), 6.277394771575927734375);
}

static inline __attribute__((always_inline))
float hlgInverseOetf(thread float& v)
{
    v = fast::max(v, 0.0);
    float _204;
    if (v <= 0.5)
    {
        _204 = (v * v) / 3.0;
    }
    else
    {
        _204 = (exp((v - 0.559910714626312255859375) / 0.1788327693939208984375) + 0.28466892242431640625) / 12.0;
    }
    return _204;
}

static inline __attribute__((always_inline))
float hlgSystemGamma(thread const float& peakNits)
{
    return 1.2000000476837158203125 + ((0.4199999868869781494140625 * log(peakNits / 1000.0)) / 2.302585124969482421875);
}

static inline __attribute__((always_inline))
float3 hlgOotf(thread const float3& e, thread const float& peakNits)
{
    float ys = dot(float3(0.2626999914646148681640625, 0.677999973297119140625, 0.0593000017106533050537109375), e);
    float _243;
    if (ys > 0.0)
    {
        float param = peakNits;
        _243 = peakNits * powr(ys, hlgSystemGamma(param) - 1.0);
    }
    else
    {
        _243 = 0.0;
    }
    float k = _243;
    return e * (k / 10000.0);
}

static inline __attribute__((always_inline))
float3 decodeCurve(thread const int& curve, thread const float3& v, thread const float& white, thread const float& hlgPeak)
{
    if (curve == 1)
    {
        float param = v.x;
        float param_1 = v.y;
        float param_2 = v.z;
        return float3(bt1886Eotf(param), bt1886Eotf(param_1), bt1886Eotf(param_2)) * white;
    }
    if (curve == 2)
    {
        float param_3 = v.x;
        float _326 = srgbEotf(param_3);
        float param_4 = v.y;
        float _330 = srgbEotf(param_4);
        float param_5 = v.z;
        float _334 = srgbEotf(param_5);
        return float3(_326, _330, _334) * white;
    }
    if (curve == 5)
    {
        return v * white;
    }
    if (curve == 3)
    {
        float param_6 = v.x;
        float param_7 = v.y;
        float param_8 = v.z;
        return float3(pqEotf(param_6), pqEotf(param_7), pqEotf(param_8));
    }
    if (curve == 4)
    {
        float param_9 = v.x;
        float _375 = hlgInverseOetf(param_9);
        float param_10 = v.y;
        float _379 = hlgInverseOetf(param_10);
        float param_11 = v.z;
        float _383 = hlgInverseOetf(param_11);
        float3 param_12 = float3(_375, _379, _383);
        float param_13 = hlgPeak;
        return hlgOotf(param_12, param_13);
    }
    return v;
}

static inline __attribute__((always_inline))
float3 sampleLutTetrahedral(texture3d<float> lut, sampler lutSmplr, thread const float3& rgb, thread const float& size)
{
    float3 p = fast::clamp(rgb, float3(0.0), float3(1.0)) * (size - 1.0);
    float3 i0 = fast::min(floor(p), float3(size - 2.0));
    float3 f = p - i0;
    int3 b = int3(i0);
    float3 c000 = lut.read(uint3(b), 0).xyz;
    float3 c111 = lut.read(uint3((b + int3(1))), 0).xyz;
    float3 ca;
    float3 cb;
    float4 w;
    if (f.x >= f.y)
    {
        if (f.y >= f.z)
        {
            ca = lut.read(uint3((b + int3(1, 0, 0))), 0).xyz;
            cb = lut.read(uint3((b + int3(1, 1, 0))), 0).xyz;
            w = float4(1.0 - f.x, f.x - f.y, f.y - f.z, f.z);
        }
        else
        {
            if (f.x >= f.z)
            {
                ca = lut.read(uint3((b + int3(1, 0, 0))), 0).xyz;
                cb = lut.read(uint3((b + int3(1, 0, 1))), 0).xyz;
                w = float4(1.0 - f.x, f.x - f.z, f.z - f.y, f.y);
            }
            else
            {
                ca = lut.read(uint3((b + int3(0, 0, 1))), 0).xyz;
                cb = lut.read(uint3((b + int3(1, 0, 1))), 0).xyz;
                w = float4(1.0 - f.z, f.z - f.x, f.x - f.y, f.y);
            }
        }
    }
    else
    {
        if (f.z > f.y)
        {
            ca = lut.read(uint3((b + int3(0, 0, 1))), 0).xyz;
            cb = lut.read(uint3((b + int3(0, 1, 1))), 0).xyz;
            w = float4(1.0 - f.z, f.z - f.y, f.y - f.x, f.x);
        }
        else
        {
            if (f.z > f.x)
            {
                ca = lut.read(uint3((b + int3(0, 1, 0))), 0).xyz;
                cb = lut.read(uint3((b + int3(0, 1, 1))), 0).xyz;
                w = float4(1.0 - f.y, f.y - f.z, f.z - f.x, f.x);
            }
            else
            {
                ca = lut.read(uint3((b + int3(0, 1, 0))), 0).xyz;
                cb = lut.read(uint3((b + int3(1, 1, 0))), 0).xyz;
                w = float4(1.0 - f.y, f.y - f.x, f.x - f.z, f.z);
            }
        }
    }
    return (((c000 * w.x) + (ca * w.y)) + (cb * w.z)) + (c111 * w.w);
}

static inline __attribute__((always_inline))
float bt1886InverseEotf(thread const float& l)
{
    return powr(fast::max(l, 0.0), 0.4166666567325592041015625);
}

static inline __attribute__((always_inline))
float srgbInverseEotf(thread float& l)
{
    l = fast::max(l, 0.0);
    float _124;
    if (l <= 0.003130800090730190277099609375)
    {
        _124 = 12.9200000762939453125 * l;
    }
    else
    {
        _124 = (1.05499994754791259765625 * powr(l, 0.4166666567325592041015625)) - 0.054999999701976776123046875;
    }
    return _124;
}

static inline __attribute__((always_inline))
float pqInverseEotf(thread const float& y)
{
    float p = powr(fast::clamp(y, 0.0, 1.0), 0.1593017578125);
    return powr((0.8359375 + (18.8515625 * p)) / (1.0 + (18.6875 * p)), 78.84375);
}

static inline __attribute__((always_inline))
float3 hlgInverseOotf(thread const float3& fd, thread const float& peakNits)
{
    float3 nits = fd * 10000.0;
    float yd = dot(float3(0.2626999914646148681640625, 0.677999973297119140625, 0.0593000017106533050537109375), nits);
    if (yd <= 0.0)
    {
        return float3(0.0);
    }
    float param = peakNits;
    float gamma = hlgSystemGamma(param);
    return nits * (powr(yd / peakNits, (1.0 - gamma) / gamma) / peakNits);
}

static inline __attribute__((always_inline))
float hlgOetf(thread float& e)
{
    e = fast::max(e, 0.0);
    float _178;
    if (e <= 0.083333335816860198974609375)
    {
        _178 = sqrt(3.0 * e);
    }
    else
    {
        _178 = (0.1788327693939208984375 * log((12.0 * e) - 0.28466892242431640625)) + 0.559910714626312255859375;
    }
    return _178;
}

static inline __attribute__((always_inline))
float3 encodeCurve(thread const int& curve, thread const float3& l, thread const float& white, thread const float& hlgPeak)
{
    if (curve == 1)
    {
        float3 s = l / float3(white);
        float param = s.x;
        float param_1 = s.y;
        float param_2 = s.z;
        return float3(bt1886InverseEotf(param), bt1886InverseEotf(param_1), bt1886InverseEotf(param_2));
    }
    if (curve == 2)
    {
        float3 s_1 = l / float3(white);
        float param_3 = s_1.x;
        float _428 = srgbInverseEotf(param_3);
        float param_4 = s_1.y;
        float _432 = srgbInverseEotf(param_4);
        float param_5 = s_1.z;
        float _436 = srgbInverseEotf(param_5);
        return float3(_428, _432, _436);
    }
    if (curve == 5)
    {
        return l / float3(white);
    }
    if (curve == 3)
    {
        float param_6 = l.x;
        float param_7 = l.y;
        float param_8 = l.z;
        return float3(pqInverseEotf(param_6), pqInverseEotf(param_7), pqInverseEotf(param_8));
    }
    if (curve == 4)
    {
        float3 param_9 = l;
        float param_10 = hlgPeak;
        float3 e = hlgInverseOotf(param_9, param_10);
        float param_11 = e.x;
        float _479 = hlgOetf(param_11);
        float param_12 = e.y;
        float _483 = hlgOetf(param_12);
        float param_13 = e.z;
        float _487 = hlgOetf(param_13);
        return float3(_479, _483, _487);
    }
    return l;
}

static inline __attribute__((always_inline))
float3 applyColourStage(thread const float3& rgb, thread const float4& stage, thread const float4& nits, thread const float4& g0, thread const float4& g1, thread const float4& g2, thread const float4& lut, texture3d<float> lutTex, sampler lutTexSmplr)
{
    if (stage.x > 0.5)
    {
        return fast::clamp(rgb, float3(0.0), float3(1.0));
    }
    int param = int(stage.y + 0.5);
    float3 param_1 = rgb;
    float param_2 = nits.x;
    float param_3 = nits.z;
    float3 l = decodeCurve(param, param_1, param_2, param_3);
    if (lut.x > 1.5)
    {
        float3 param_4 = l;
        float param_5 = lut.x;
        l = mix(l, sampleLutTetrahedral(lutTex, lutTexSmplr, param_4, param_5), float3(nits.w));
    }
    if (stage.w < 0.5)
    {
        l = fast::max(float3(dot(g0.xyz, l), dot(g1.xyz, l), dot(g2.xyz, l)), float3(0.0));
    }
    int param_6 = int(stage.z + 0.5);
    float3 param_7 = l;
    float param_8 = nits.y;
    float param_9 = nits.z;
    return fast::clamp(encodeCurve(param_6, param_7, param_8, param_9), float3(0.0), float3(1.0));
}

fragment colour_fs_out colour_fs(colour_fs_in in [[stage_in]], constant ColourUniforms& u [[buffer(1)]], texture2d<float> uSource [[texture(2)]], texture3d<float> uLut [[texture(3)]], sampler uSourceSmplr [[sampler(2)]], sampler uLutSmplr [[sampler(3)]])
{
    colour_fs_out out = {};
    float4 s = uSource.sample(uSourceSmplr, in.vUv);
    float _872;
    if (u.flags.x > 0.5)
    {
        _872 = s.w;
    }
    else
    {
        _872 = 1.0;
    }
    float a = _872;
    float3 _882;
    if (a > 0.0)
    {
        _882 = s.xyz / float3(a);
    }
    else
    {
        _882 = float3(0.0);
    }
    float3 straight = _882;
    float3 param = straight;
    float4 param_1 = u.stage;
    float4 param_2 = u.nits;
    float4 param_3 = u.gamut0;
    float4 param_4 = u.gamut1;
    float4 param_5 = u.gamut2;
    float4 param_6 = u.lut;
    float3 rgb = applyColourStage(param, param_1, param_2, param_3, param_4, param_5, param_6, uLut, uLutSmplr);
    out.oColor = float4(rgb * a, a);
    return out;
}

