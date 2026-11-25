#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

// Implementation of signed integer mod accurate to SPIR-V specification
template<typename Tx, typename Ty>
inline Tx spvSMod(Tx x, Ty y)
{
    Tx remainder = x - y * (x / y);
    return select(Tx(remainder + y), remainder, remainder == 0 || (x >= 0) == (y >= 0));
}

struct ColourStage
{
    float4 stage;
    float4 nits;
    float4 eetf;
    float4 eetf709;
    float4 gamut0;
    float4 gamut1;
    float4 gamut2;
    float4 sdr0;
    float4 sdr1;
    float4 sdr2;
    float4 modes;
    float4 lut;
    float4 lutMin3;
    float4 lutMax3;
    float4 lutMin1;
    float4 lutMax1;
};

struct ColourStage_1
{
    float4 stage;
    float4 nits;
    float4 eetf;
    float4 eetf709;
    float4 gamut0;
    float4 gamut1;
    float4 gamut2;
    float4 sdr0;
    float4 sdr1;
    float4 sdr2;
    float4 modes;
    float4 lut;
    float4 lutMin3;
    float4 lutMax3;
    float4 lutMin1;
    float4 lutMax1;
};

struct ColourUniforms
{
    ColourStage_1 colour;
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
float appleLogDecode(thread const float& p)
{
    float pt = 0.2085553109645843505859375;
    if (p >= pt)
    {
        return exp2((p - 0.693369448184967041015625) / 0.085504792630672454833984375) - 0.00964052043855190277099609375;
    }
    if (p >= 0.0)
    {
        return sqrt(p / 47.287113189697265625) + (-0.0564108788967132568359375);
    }
    return -0.0564108788967132568359375;
}

static inline __attribute__((always_inline))
float hlgInverseOetf(thread float& v)
{
    v = fast::max(v, 0.0);
    float _269;
    if (v <= 0.5)
    {
        _269 = (v * v) / 3.0;
    }
    else
    {
        _269 = (exp((v - 0.559910714626312255859375) / 0.1788327693939208984375) + 0.28466892242431640625) / 12.0;
    }
    return _269;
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
    float _308;
    if (ys > 0.0)
    {
        float param = peakNits;
        _308 = peakNits * powr(ys, hlgSystemGamma(param) - 1.0);
    }
    else
    {
        _308 = 0.0;
    }
    float k = _308;
    return e * (k / 10000.0);
}

static inline __attribute__((always_inline))
float3 appleLogToDisplay(thread const float3& v, thread const float& hlgPeak)
{
    float param = v.x;
    float param_1 = v.y;
    float param_2 = v.z;
    float param_3 = 0.75;
    float _969 = hlgInverseOetf(param_3);
    float3 scene = fast::max(float3(appleLogDecode(param), appleLogDecode(param_1), appleLogDecode(param_2)), float3(0.0)) * _969;
    float3 param_4 = scene;
    float param_5 = hlgPeak;
    return hlgOotf(param_4, param_5);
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
    float _168;
    if (v <= 0.040449999272823333740234375)
    {
        _168 = v / 12.9200000762939453125;
    }
    else
    {
        _168 = powr((v + 0.054999999701976776123046875) / 1.05499994754791259765625, 2.400000095367431640625);
    }
    return _168;
}

static inline __attribute__((always_inline))
float pqEotf(thread const float& e)
{
    float p = powr(fast::clamp(e, 0.0, 1.0), 0.0126833133399486541748046875);
    return powr(fast::max(p - 0.8359375, 0.0) / (18.8515625 - (18.6875 * p)), 6.277394771575927734375);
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
        float _391 = srgbEotf(param_3);
        float param_4 = v.y;
        float _395 = srgbEotf(param_4);
        float param_5 = v.z;
        float _399 = srgbEotf(param_5);
        return float3(_391, _395, _399) * white;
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
        float _440 = hlgInverseOetf(param_9);
        float param_10 = v.y;
        float _444 = hlgInverseOetf(param_10);
        float param_11 = v.z;
        float _448 = hlgInverseOetf(param_11);
        float3 param_12 = float3(_440, _444, _448);
        float param_13 = hlgPeak;
        return hlgOotf(param_12, param_13);
    }
    return v;
}

static inline __attribute__((always_inline))
float3 applyGamut(thread const int& mode, thread const float3& l, thread const float4& r0, thread const float4& r1, thread const float4& r2)
{
    if (mode == 0)
    {
        return l;
    }
    float3 m = float3(dot(r0.xyz, l), dot(r1.xyz, l), dot(r2.xyz, l));
    if (mode == 1)
    {
        return fast::max(m, float3(0.0));
    }
    float y = dot(float3(r0.w, r1.w, r2.w), m);
    if (y <= 0.0)
    {
        return float3(0.0);
    }
    float3 d = (float3(y) - m) / float3(y);
    float reach = fast::max(d.x, fast::max(d.y, d.z));
    if (reach <= 0.800000011920928955078125)
    {
        return m;
    }
    float over = reach - 0.800000011920928955078125;
    float compressed = 0.800000011920928955078125 + (over / (1.0 + (over / 0.20000000298023223876953125)));
    return fast::max(float3(y) - ((float3(y) - m) * (compressed / reach)), float3(0.0));
}

static inline __attribute__((always_inline))
float3 lut1dAt(texture2d<float> lut, sampler lutSmplr, thread const int& i)
{
    return lut.read(uint2(int2(spvSMod(i, 256), i / 256)), 0).xyz;
}

static inline __attribute__((always_inline))
float3 sampleLut1d(texture2d<float> lut, sampler lutSmplr, thread const float3& rgb, thread const float& size)
{
    float3 p = fast::clamp(rgb, float3(0.0), float3(1.0)) * (size - 1.0);
    float3 i0 = fast::min(floor(p), float3(size - 2.0));
    float3 f = p - i0;
    int3 i = int3(i0);
    int param = i.x;
    int param_1 = i.x + 1;
    float r = mix(lut1dAt(lut, lutSmplr, param).x, lut1dAt(lut, lutSmplr, param_1).x, f.x);
    int param_2 = i.y;
    int param_3 = i.y + 1;
    float g = mix(lut1dAt(lut, lutSmplr, param_2).y, lut1dAt(lut, lutSmplr, param_3).y, f.y);
    int param_4 = i.z;
    int param_5 = i.z + 1;
    float b = mix(lut1dAt(lut, lutSmplr, param_4).z, lut1dAt(lut, lutSmplr, param_5).z, f.z);
    return float3(r, g, b);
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
float3 sampleLut(thread const ColourStage& c, thread float3& v, texture3d<float> lut3, sampler lut3Smplr, texture2d<float> lut1, sampler lut1Smplr)
{
    if (c.lut.y > 1.5)
    {
        float3 param = (v - c.lutMin1.xyz) / (c.lutMax1.xyz - c.lutMin1.xyz);
        float param_1 = c.lut.y;
        v = sampleLut1d(lut1, lut1Smplr, param, param_1);
    }
    if (c.lut.x > 1.5)
    {
        float3 param_2 = (v - c.lutMin3.xyz) / (c.lutMax3.xyz - c.lutMin3.xyz);
        float param_3 = c.lut.x;
        v = sampleLutTetrahedral(lut3, lut3Smplr, param_2, param_3);
    }
    return v;
}

static inline __attribute__((always_inline))
float pqInverseEotf(thread const float& y)
{
    float p = powr(fast::clamp(y, 0.0, 1.0), 0.1593017578125);
    return powr((0.8359375 + (18.8515625 * p)) / (1.0 + (18.6875 * p)), 78.84375);
}

static inline __attribute__((always_inline))
float hermite(thread const float& t, thread const float& ks, thread const float& maxLum)
{
    float t2 = t * t;
    float t3 = t2 * t;
    return (((((2.0 * t3) - (3.0 * t2)) + 1.0) * ks) + (((t3 - (2.0 * t2)) + t) * (1.0 - ks))) + ((((-2.0) * t3) + (3.0 * t2)) * maxLum);
}

static inline __attribute__((always_inline))
float eetfInverse(thread const float& pq, thread const float4& e)
{
    if (e.y <= 0.0)
    {
        return pq;
    }
    float e2 = fast::max((pq - e.x) / e.y, 0.0);
    bool _1089 = e2 < e.w;
    bool _1096;
    if (!_1089)
    {
        _1096 = e.w >= 1.0;
    }
    else
    {
        _1096 = _1089;
    }
    if (_1096)
    {
        return (e2 * e.y) + e.x;
    }
    if (e2 >= e.z)
    {
        return e.y + e.x;
    }
    float lo = 0.0;
    float hi = 1.0;
    for (int i = 0; i < 24; i++)
    {
        float t = 0.5 * (lo + hi);
        float param = t;
        float param_1 = e.w;
        float param_2 = e.z;
        if (hermite(param, param_1, param_2) < e2)
        {
            lo = t;
        }
        else
        {
            hi = t;
        }
    }
    return ((e.w + ((0.5 * (lo + hi)) * (1.0 - e.w))) * e.y) + e.x;
}

static inline __attribute__((always_inline))
float eetfForward(thread const float& pq, thread const float4& e)
{
    if (e.y <= 0.0)
    {
        return pq;
    }
    float e1 = fast::clamp((pq - e.x) / e.y, 0.0, 1.0);
    float e2 = e1;
    bool _1036 = e1 >= e.w;
    bool _1042;
    if (_1036)
    {
        _1042 = e.w < 1.0;
    }
    else
    {
        _1042 = _1036;
    }
    if (_1042)
    {
        float param = (e1 - e.w) / (1.0 - e.w);
        float param_1 = e.w;
        float param_2 = e.z;
        e2 = hermite(param, param_1, param_2);
    }
    return (e2 * e.y) + e.x;
}

static inline __attribute__((always_inline))
float3 toneMapMaxRgb(thread const float3& l, thread const float4& e, thread const bool& _inverse)
{
    float m = fast::max(l.x, fast::max(l.y, l.z));
    if (m <= 0.0)
    {
        return fast::max(l, float3(0.0));
    }
    float param = m;
    float p = pqInverseEotf(param);
    float _1194;
    if (_inverse)
    {
        float param_1 = p;
        float4 param_2 = e;
        _1194 = eetfInverse(param_1, param_2);
    }
    else
    {
        float param_3 = p;
        float4 param_4 = e;
        _1194 = eetfForward(param_3, param_4);
    }
    float q = _1194;
    float param_5 = q;
    return l * (pqEotf(param_5) / m);
}

static inline __attribute__((always_inline))
float srgbInverseEotf(thread float& l)
{
    l = fast::max(l, 0.0);
    float _189;
    if (l <= 0.003130800090730190277099609375)
    {
        _189 = 12.9200000762939453125 * l;
    }
    else
    {
        _189 = (1.05499994754791259765625 * powr(l, 0.4166666567325592041015625)) - 0.054999999701976776123046875;
    }
    return _189;
}

static inline __attribute__((always_inline))
float bt1886InverseEotf(thread const float& l)
{
    return powr(fast::max(l, 0.0), 0.4166666567325592041015625);
}

static inline __attribute__((always_inline))
float3 sdrEncode(thread const int& curve, thread const float3& l)
{
    float3 _1366;
    if (curve == 2)
    {
        float param = l.x;
        float _1372 = srgbInverseEotf(param);
        float param_1 = l.y;
        float _1376 = srgbInverseEotf(param_1);
        float param_2 = l.z;
        float _1380 = srgbInverseEotf(param_2);
        _1366 = float3(_1372, _1376, _1380);
    }
    else
    {
        float param_3 = l.x;
        float param_4 = l.y;
        float param_5 = l.z;
        _1366 = float3(bt1886InverseEotf(param_3), bt1886InverseEotf(param_4), bt1886InverseEotf(param_5));
    }
    return _1366;
}

static inline __attribute__((always_inline))
float3 sdrDecode(thread const int& curve, thread const float3& v)
{
    float3 _1401;
    if (curve == 2)
    {
        float param = v.x;
        float _1407 = srgbEotf(param);
        float param_1 = v.y;
        float _1411 = srgbEotf(param_1);
        float param_2 = v.z;
        float _1415 = srgbEotf(param_2);
        _1401 = float3(_1407, _1411, _1415);
    }
    else
    {
        float param_3 = v.x;
        float param_4 = v.y;
        float param_5 = v.z;
        _1401 = float3(bt1886Eotf(param_3), bt1886Eotf(param_4), bt1886Eotf(param_5));
    }
    return _1401;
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
    float _243;
    if (e <= 0.083333335816860198974609375)
    {
        _243 = sqrt(3.0 * e);
    }
    else
    {
        _243 = (0.1788327693939208984375 * log((12.0 * e) - 0.28466892242431640625)) + 0.559910714626312255859375;
    }
    return _243;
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
        float _493 = srgbInverseEotf(param_3);
        float param_4 = s_1.y;
        float _497 = srgbInverseEotf(param_4);
        float param_5 = s_1.z;
        float _501 = srgbInverseEotf(param_5);
        return float3(_493, _497, _501);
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
        float _544 = hlgOetf(param_11);
        float param_12 = e.y;
        float _548 = hlgOetf(param_12);
        float param_13 = e.z;
        float _552 = hlgOetf(param_13);
        return float3(_544, _548, _552);
    }
    return l;
}

static inline __attribute__((always_inline))
float3 applyColourStage(thread const float3& rgb, thread const ColourStage& c, texture3d<float> lut3, sampler lut3Smplr, texture2d<float> lut1, sampler lut1Smplr)
{
    if (c.stage.x > 0.5)
    {
        return fast::clamp(rgb, float3(0.0), float3(1.0));
    }
    int decode = int(c.stage.y + 0.5);
    float3 _1453;
    if (decode == 6)
    {
        float3 param = rgb;
        float param_1 = c.nits.z;
        _1453 = appleLogToDisplay(param, param_1);
    }
    else
    {
        int param_2 = decode;
        float3 param_3 = rgb;
        float param_4 = c.nits.x;
        float param_5 = c.nits.z;
        _1453 = decodeCurve(param_2, param_3, param_4, param_5);
    }
    float3 l = _1453;
    int flags = int(c.stage.w + 0.5);
    int mode = int(c.modes.x + 0.5);
    float strength = fast::clamp(c.nits.w, 0.0, 1.0);
    if (mode == 2)
    {
        int param_6 = int(c.modes.z + 0.5);
        float3 param_7 = l;
        float4 param_8 = c.sdr0;
        float4 param_9 = c.sdr1;
        float4 param_10 = c.sdr2;
        float3 x = applyGamut(param_6, param_7, param_8, param_9, param_10) / float3(0.0203000009059906005859375);
        ColourStage param_11 = c;
        float3 param_12 = x;
        float3 _1523 = sampleLut(param_11, param_12, lut3, lut3Smplr, lut1, lut1Smplr);
        x = mix(x, _1523, float3(strength));
        l = fast::max(x, float3(0.0)) * 0.0203000009059906005859375;
    }
    else
    {
        if ((mode == 1) || (mode == 3))
        {
            float3 _1542;
            if ((flags & 2) != 0)
            {
                float3 param_13 = l;
                float4 param_14 = c.eetf709;
                bool param_15 = false;
                _1542 = toneMapMaxRgb(param_13, param_14, param_15);
            }
            else
            {
                _1542 = l;
            }
            float3 t = _1542;
            int param_16 = int(c.modes.z + 0.5);
            float3 param_17 = t;
            float4 param_18 = c.sdr0;
            float4 param_19 = c.sdr1;
            float4 param_20 = c.sdr2;
            float3 s709 = applyGamut(param_16, param_17, param_18, param_19, param_20);
            int curve = int(c.modes.w + 0.5);
            int param_21 = curve;
            float3 param_22 = s709 / float3(0.0203000009059906005859375);
            float3 base = fast::clamp(sdrEncode(param_21, param_22), float3(0.0), float3(1.0));
            float3 lutIn = select(rgb, base, bool3(mode == 1));
            ColourStage param_23 = c;
            float3 param_24 = lutIn;
            float3 _1604 = sampleLut(param_23, param_24, lut3, lut3Smplr, lut1, lut1Smplr);
            float3 o = fast::clamp(mix(base, _1604, float3(strength)), float3(0.0), float3(1.0));
            int param_25 = curve;
            float3 param_26 = o;
            l = sdrDecode(param_25, param_26) * 0.0203000009059906005859375;
            if ((flags & 4) != 0)
            {
                float3 param_27 = l;
                float4 param_28 = c.eetf709;
                bool param_29 = true;
                l = toneMapMaxRgb(param_27, param_28, param_29);
            }
        }
    }
    if ((flags & 1) != 0)
    {
        float3 param_30 = l;
        float4 param_31 = c.eetf;
        bool param_32 = false;
        l = toneMapMaxRgb(param_30, param_31, param_32);
    }
    int param_33 = int(c.modes.y + 0.5);
    float3 param_34 = l;
    float4 param_35 = c.gamut0;
    float4 param_36 = c.gamut1;
    float4 param_37 = c.gamut2;
    l = applyGamut(param_33, param_34, param_35, param_36, param_37);
    int param_38 = int(c.stage.z + 0.5);
    float3 param_39 = l;
    float param_40 = c.nits.y;
    float param_41 = c.nits.z;
    return fast::clamp(encodeCurve(param_38, param_39, param_40, param_41), float3(0.0), float3(1.0));
}

fragment colour_fs_out colour_fs(colour_fs_in in [[stage_in]], constant ColourUniforms& u [[buffer(1)]], texture2d<float> uSource [[texture(2)]], texture3d<float> uLut [[texture(3)]], texture2d<float> uLut1d [[texture(4)]], sampler uSourceSmplr [[sampler(2)]], sampler uLutSmplr [[sampler(3)]], sampler uLut1dSmplr [[sampler(4)]])
{
    colour_fs_out out = {};
    float4 s = uSource.sample(uSourceSmplr, in.vUv);
    float _1695;
    if (u.flags.x > 0.5)
    {
        _1695 = s.w;
    }
    else
    {
        _1695 = 1.0;
    }
    float a = _1695;
    float3 _1705;
    if (a > 0.0)
    {
        _1705 = s.xyz / float3(a);
    }
    else
    {
        _1705 = float3(0.0);
    }
    float3 straight = _1705;
    float3 param = straight;
    ColourStage param_1;
    param_1.stage = u.colour.stage;
    param_1.nits = u.colour.nits;
    param_1.eetf = u.colour.eetf;
    param_1.eetf709 = u.colour.eetf709;
    param_1.gamut0 = u.colour.gamut0;
    param_1.gamut1 = u.colour.gamut1;
    param_1.gamut2 = u.colour.gamut2;
    param_1.sdr0 = u.colour.sdr0;
    param_1.sdr1 = u.colour.sdr1;
    param_1.sdr2 = u.colour.sdr2;
    param_1.modes = u.colour.modes;
    param_1.lut = u.colour.lut;
    param_1.lutMin3 = u.colour.lutMin3;
    param_1.lutMax3 = u.colour.lutMax3;
    param_1.lutMin1 = u.colour.lutMin1;
    param_1.lutMax1 = u.colour.lutMax1;
    float3 rgb = applyColourStage(param, param_1, uLut, uLutSmplr, uLut1d, uLut1dSmplr);
    out.oColor = float4(rgb * a, a);
    return out;
}

