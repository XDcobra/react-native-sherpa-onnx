#pragma clang diagnostic ignored "-Wmissing-prototypes"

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

struct draw_fs_out
{
    float4 oColor [[color(0)]];
};

static inline __attribute__((always_inline))
float2 boxLocal(thread float4& gl_FragCoord, constant DrawUniforms& u)
{
    float _1010;
    if (u.target.w > 0.5)
    {
        _1010 = u.target.y - gl_FragCoord.y;
    }
    else
    {
        _1010 = gl_FragCoord.y;
    }
    float2 c = float2(gl_FragCoord.x, _1010);
    float2 d = c - u.box.xy;
    float2 m = float2((d.x * u.rot.x) + (d.y * u.rot.y), ((-d.x) * u.rot.y) + (d.y * u.rot.x));
    return float2(m.x * u.rot.z, m.y);
}

static inline __attribute__((always_inline))
float roundedBoxDistance(thread const float2& p, thread const float2& halfSize, thread const float& r)
{
    float2 q = (abs(p) - halfSize) + float2(r);
    return (length(fast::max(q, float2(0.0))) + fast::min(fast::max(q.x, q.y), 0.0)) - r;
}

static inline __attribute__((always_inline))
float4 sampleBilinear(texture2d<float> t, sampler tSmplr, thread const float2& uv)
{
    int2 size = int2(t.get_width(), t.get_height());
    float2 p = (uv * float2(size)) - float2(0.5);
    float2 f = floor(p);
    float2 w = p - f;
    int2 lo = int2(0);
    int2 hi = size - int2(1);
    int2 i0 = clamp(int2(f), lo, hi);
    int2 i1 = clamp(int2(f) + int2(1), lo, hi);
    float4 a = t.read(uint2(int2(i0.x, i0.y)), 0);
    float4 b = t.read(uint2(int2(i1.x, i0.y)), 0);
    float4 c = t.read(uint2(int2(i0.x, i1.y)), 0);
    float4 d = t.read(uint2(int2(i1.x, i1.y)), 0);
    float4 top = a + ((b - a) * w.x);
    float4 bot = c + ((d - c) * w.x);
    return top + ((bot - top) * w.y);
}

static inline __attribute__((always_inline))
float bt1886Eotf(thread const float& v)
{
    return powr(fast::max(v, 0.0), 2.400000095367431640625);
}

static inline __attribute__((always_inline))
float srgbEotf(thread float& v)
{
    v = fast::max(v, 0.0);
    float _122;
    if (v <= 0.040449999272823333740234375)
    {
        _122 = v / 12.9200000762939453125;
    }
    else
    {
        _122 = powr((v + 0.054999999701976776123046875) / 1.05499994754791259765625, 2.400000095367431640625);
    }
    return _122;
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
    float _223;
    if (v <= 0.5)
    {
        _223 = (v * v) / 3.0;
    }
    else
    {
        _223 = (exp((v - 0.559910714626312255859375) / 0.1788327693939208984375) + 0.28466892242431640625) / 12.0;
    }
    return _223;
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
    float _262;
    if (ys > 0.0)
    {
        float param = peakNits;
        _262 = peakNits * powr(ys, hlgSystemGamma(param) - 1.0);
    }
    else
    {
        _262 = 0.0;
    }
    float k = _262;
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
        float _345 = srgbEotf(param_3);
        float param_4 = v.y;
        float _349 = srgbEotf(param_4);
        float param_5 = v.z;
        float _353 = srgbEotf(param_5);
        return float3(_345, _349, _353) * white;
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
        float _394 = hlgInverseOetf(param_9);
        float param_10 = v.y;
        float _398 = hlgInverseOetf(param_10);
        float param_11 = v.z;
        float _402 = hlgInverseOetf(param_11);
        float3 param_12 = float3(_394, _398, _402);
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
    float _143;
    if (l <= 0.003130800090730190277099609375)
    {
        _143 = 12.9200000762939453125 * l;
    }
    else
    {
        _143 = (1.05499994754791259765625 * powr(l, 0.4166666567325592041015625)) - 0.054999999701976776123046875;
    }
    return _143;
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
    float _197;
    if (e <= 0.083333335816860198974609375)
    {
        _197 = sqrt(3.0 * e);
    }
    else
    {
        _197 = (0.1788327693939208984375 * log((12.0 * e) - 0.28466892242431640625)) + 0.559910714626312255859375;
    }
    return _197;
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
        float _447 = srgbInverseEotf(param_3);
        float param_4 = s_1.y;
        float _451 = srgbInverseEotf(param_4);
        float param_5 = s_1.z;
        float _455 = srgbInverseEotf(param_5);
        return float3(_447, _451, _455);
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
        float _498 = hlgOetf(param_11);
        float param_12 = e.y;
        float _502 = hlgOetf(param_12);
        float param_13 = e.z;
        float _506 = hlgOetf(param_13);
        return float3(_498, _502, _506);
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

fragment draw_fs_out draw_fs(constant DrawUniforms& u [[buffer(1)]], texture2d<float> uSource [[texture(2)]], texture3d<float> uLut [[texture(3)]], sampler uSourceSmplr [[sampler(2)]], sampler uLutSmplr [[sampler(3)]], float4 gl_FragCoord [[position]])
{
    draw_fs_out out = {};
    float2 vLocal = boxLocal(gl_FragCoord, u);
    float2 halfSize = u.box.zw;
    int shape = int(u.mask.x + 0.5);
    float shortest = fast::min(halfSize.x, halfSize.y);
    float _1085;
    if (shape == 2)
    {
        _1085 = fast::clamp(u.mask.y, 0.0, shortest);
    }
    else
    {
        _1085 = (shape == 3) ? shortest : 0.0;
    }
    float r = _1085;
    float feather = fast::max(u.mask.z, 9.9999999747524270787835121154785e-07);
    float2 param = vLocal;
    float2 param_1 = halfSize;
    float param_2 = r;
    float d = roundedBoxDistance(param, param_1, param_2);
    float _1114;
    if (shape == 0)
    {
        _1114 = 1.0;
    }
    else
    {
        _1114 = fast::clamp(0.5 - (d / feather), 0.0, 1.0);
    }
    float coverage = _1114;
    float2 uv = u.src.xy + (((vLocal / (halfSize * 2.0)) + float2(0.5)) * u.src.zw);
    float2 param_3 = uv;
    float4 s = sampleBilinear(uSource, uSourceSmplr, param_3);
    float _1149;
    if (u.border.y > 0.5)
    {
        _1149 = s.w;
    }
    else
    {
        _1149 = 1.0;
    }
    float a = _1149;
    float3 _1159;
    if (a > 0.0)
    {
        _1159 = s.xyz / float3(a);
    }
    else
    {
        _1159 = float3(0.0);
    }
    float3 straight = _1159;
    float3 param_4 = straight;
    float4 param_5 = u.stage;
    float4 param_6 = u.nits;
    float4 param_7 = u.gamut0;
    float4 param_8 = u.gamut1;
    float4 param_9 = u.gamut2;
    float4 param_10 = u.lut;
    float3 rgb = applyColourStage(param_4, param_5, param_6, param_7, param_8, param_9, param_10, uLut, uLutSmplr);
    float4 layer = float4(rgb * a, a);
    if (u.border.x > 0.0)
    {
        float ba = fast::clamp(0.5 - (((-d) - u.border.x) / feather), 0.0, 1.0) * u.borderColor.w;
        layer = float4(u.borderColor.xyz * ba, ba) + (layer * (1.0 - ba));
    }
    out.oColor = layer * (coverage * fast::clamp(u.mask.w, 0.0, 1.0));
    return out;
}

