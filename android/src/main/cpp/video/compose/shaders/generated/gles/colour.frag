#version 300 es
precision highp float;
precision highp int;

struct ColourStage
{
    highp vec4 stage;
    highp vec4 nits;
    highp vec4 eetf;
    highp vec4 eetf709;
    highp vec4 gamut0;
    highp vec4 gamut1;
    highp vec4 gamut2;
    highp vec4 sdr0;
    highp vec4 sdr1;
    highp vec4 sdr2;
    highp vec4 modes;
    highp vec4 lut;
    highp vec4 lutMin3;
    highp vec4 lutMax3;
    highp vec4 lutMin1;
    highp vec4 lutMax1;
};

layout(std140) uniform ColourUniforms
{
    ColourStage colour;
    highp vec4 flags;
} u;

layout(std140) uniform PassUniforms
{
    highp vec4 target;
} rt;

uniform highp sampler2D uSource;
uniform highp sampler3D uLut;
uniform highp sampler2D uLut1d;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

highp float appleLogDecode(highp float p)
{
    highp float pt = 0.2085553109645843505859375;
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

highp float hlgInverseOetf(inout highp float v)
{
    v = max(v, 0.0);
    highp float _269;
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

highp float hlgSystemGamma(highp float peakNits)
{
    return 1.2000000476837158203125 + ((0.4199999868869781494140625 * log(peakNits / 1000.0)) / 2.302585124969482421875);
}

highp vec3 hlgOotf(highp vec3 e, highp float peakNits)
{
    highp float ys = dot(vec3(0.2626999914646148681640625, 0.677999973297119140625, 0.0593000017106533050537109375), e);
    highp float _308;
    if (ys > 0.0)
    {
        highp float param = peakNits;
        _308 = peakNits * pow(ys, hlgSystemGamma(param) - 1.0);
    }
    else
    {
        _308 = 0.0;
    }
    highp float k = _308;
    return e * (k / 10000.0);
}

highp vec3 appleLogToDisplay(highp vec3 v, highp float hlgPeak)
{
    highp float param = v.x;
    highp float param_1 = v.y;
    highp float param_2 = v.z;
    highp float param_3 = 0.75;
    highp float _969 = hlgInverseOetf(param_3);
    highp vec3 scene = max(vec3(appleLogDecode(param), appleLogDecode(param_1), appleLogDecode(param_2)), vec3(0.0)) * _969;
    highp vec3 param_4 = scene;
    highp float param_5 = hlgPeak;
    return hlgOotf(param_4, param_5);
}

highp float bt1886Eotf(highp float v)
{
    return pow(max(v, 0.0), 2.400000095367431640625);
}

highp float srgbEotf(inout highp float v)
{
    v = max(v, 0.0);
    highp float _168;
    if (v <= 0.040449999272823333740234375)
    {
        _168 = v / 12.9200000762939453125;
    }
    else
    {
        _168 = pow((v + 0.054999999701976776123046875) / 1.05499994754791259765625, 2.400000095367431640625);
    }
    return _168;
}

highp float pqEotf(highp float e)
{
    highp float p = pow(clamp(e, 0.0, 1.0), 0.0126833133399486541748046875);
    return pow(max(p - 0.8359375, 0.0) / (18.8515625 - (18.6875 * p)), 6.277394771575927734375);
}

highp vec3 decodeCurve(int curve, highp vec3 v, highp float white, highp float hlgPeak)
{
    if (curve == 1)
    {
        highp float param = v.x;
        highp float param_1 = v.y;
        highp float param_2 = v.z;
        return vec3(bt1886Eotf(param), bt1886Eotf(param_1), bt1886Eotf(param_2)) * white;
    }
    if (curve == 2)
    {
        highp float param_3 = v.x;
        highp float _391 = srgbEotf(param_3);
        highp float param_4 = v.y;
        highp float _395 = srgbEotf(param_4);
        highp float param_5 = v.z;
        highp float _399 = srgbEotf(param_5);
        return vec3(_391, _395, _399) * white;
    }
    if (curve == 5)
    {
        return v * white;
    }
    if (curve == 3)
    {
        highp float param_6 = v.x;
        highp float param_7 = v.y;
        highp float param_8 = v.z;
        return vec3(pqEotf(param_6), pqEotf(param_7), pqEotf(param_8));
    }
    if (curve == 4)
    {
        highp float param_9 = v.x;
        highp float _440 = hlgInverseOetf(param_9);
        highp float param_10 = v.y;
        highp float _444 = hlgInverseOetf(param_10);
        highp float param_11 = v.z;
        highp float _448 = hlgInverseOetf(param_11);
        highp vec3 param_12 = vec3(_440, _444, _448);
        highp float param_13 = hlgPeak;
        return hlgOotf(param_12, param_13);
    }
    return v;
}

highp vec3 applyGamut(int mode, highp vec3 l, highp vec4 r0, highp vec4 r1, highp vec4 r2)
{
    if (mode == 0)
    {
        return l;
    }
    highp vec3 m = vec3(dot(r0.xyz, l), dot(r1.xyz, l), dot(r2.xyz, l));
    if (mode == 1)
    {
        return max(m, vec3(0.0));
    }
    highp float y = dot(vec3(r0.w, r1.w, r2.w), m);
    if (y <= 0.0)
    {
        return vec3(0.0);
    }
    highp vec3 d = (vec3(y) - m) / vec3(y);
    highp float reach = max(d.x, max(d.y, d.z));
    if (reach <= 0.800000011920928955078125)
    {
        return m;
    }
    highp float over = reach - 0.800000011920928955078125;
    highp float compressed = 0.800000011920928955078125 + (over / (1.0 + (over / 0.20000000298023223876953125)));
    return max(vec3(y) - ((vec3(y) - m) * (compressed / reach)), vec3(0.0));
}

highp vec3 lut1dAt(highp sampler2D lut, int i)
{
    return texelFetch(lut, ivec2(i % 256, i / 256), 0).xyz;
}

highp vec3 sampleLut1d(highp sampler2D lut, highp vec3 rgb, highp float size)
{
    highp vec3 p = clamp(rgb, vec3(0.0), vec3(1.0)) * (size - 1.0);
    highp vec3 i0 = min(floor(p), vec3(size - 2.0));
    highp vec3 f = p - i0;
    ivec3 i = ivec3(i0);
    int param = i.x;
    int param_1 = i.x + 1;
    highp float r = mix(lut1dAt(lut, param).x, lut1dAt(lut, param_1).x, f.x);
    int param_2 = i.y;
    int param_3 = i.y + 1;
    highp float g = mix(lut1dAt(lut, param_2).y, lut1dAt(lut, param_3).y, f.y);
    int param_4 = i.z;
    int param_5 = i.z + 1;
    highp float b = mix(lut1dAt(lut, param_4).z, lut1dAt(lut, param_5).z, f.z);
    return vec3(r, g, b);
}

highp vec3 sampleLutTetrahedral(highp sampler3D lut, highp vec3 rgb, highp float size)
{
    highp vec3 p = clamp(rgb, vec3(0.0), vec3(1.0)) * (size - 1.0);
    highp vec3 i0 = min(floor(p), vec3(size - 2.0));
    highp vec3 f = p - i0;
    ivec3 b = ivec3(i0);
    highp vec3 c000 = texelFetch(lut, b, 0).xyz;
    highp vec3 c111 = texelFetch(lut, b + ivec3(1), 0).xyz;
    highp vec3 ca;
    highp vec3 cb;
    highp vec4 w;
    if (f.x >= f.y)
    {
        if (f.y >= f.z)
        {
            ca = texelFetch(lut, b + ivec3(1, 0, 0), 0).xyz;
            cb = texelFetch(lut, b + ivec3(1, 1, 0), 0).xyz;
            w = vec4(1.0 - f.x, f.x - f.y, f.y - f.z, f.z);
        }
        else
        {
            if (f.x >= f.z)
            {
                ca = texelFetch(lut, b + ivec3(1, 0, 0), 0).xyz;
                cb = texelFetch(lut, b + ivec3(1, 0, 1), 0).xyz;
                w = vec4(1.0 - f.x, f.x - f.z, f.z - f.y, f.y);
            }
            else
            {
                ca = texelFetch(lut, b + ivec3(0, 0, 1), 0).xyz;
                cb = texelFetch(lut, b + ivec3(1, 0, 1), 0).xyz;
                w = vec4(1.0 - f.z, f.z - f.x, f.x - f.y, f.y);
            }
        }
    }
    else
    {
        if (f.z > f.y)
        {
            ca = texelFetch(lut, b + ivec3(0, 0, 1), 0).xyz;
            cb = texelFetch(lut, b + ivec3(0, 1, 1), 0).xyz;
            w = vec4(1.0 - f.z, f.z - f.y, f.y - f.x, f.x);
        }
        else
        {
            if (f.z > f.x)
            {
                ca = texelFetch(lut, b + ivec3(0, 1, 0), 0).xyz;
                cb = texelFetch(lut, b + ivec3(0, 1, 1), 0).xyz;
                w = vec4(1.0 - f.y, f.y - f.z, f.z - f.x, f.x);
            }
            else
            {
                ca = texelFetch(lut, b + ivec3(0, 1, 0), 0).xyz;
                cb = texelFetch(lut, b + ivec3(1, 1, 0), 0).xyz;
                w = vec4(1.0 - f.y, f.y - f.x, f.x - f.z, f.z);
            }
        }
    }
    return (((c000 * w.x) + (ca * w.y)) + (cb * w.z)) + (c111 * w.w);
}

highp vec3 sampleLut(ColourStage c, inout highp vec3 v, highp sampler3D lut3, highp sampler2D lut1)
{
    if (c.lut.y > 1.5)
    {
        highp vec3 param = (v - c.lutMin1.xyz) / (c.lutMax1.xyz - c.lutMin1.xyz);
        highp float param_1 = c.lut.y;
        v = sampleLut1d(lut1, param, param_1);
    }
    if (c.lut.x > 1.5)
    {
        highp vec3 param_2 = (v - c.lutMin3.xyz) / (c.lutMax3.xyz - c.lutMin3.xyz);
        highp float param_3 = c.lut.x;
        v = sampleLutTetrahedral(lut3, param_2, param_3);
    }
    return v;
}

highp float pqInverseEotf(highp float y)
{
    highp float p = pow(clamp(y, 0.0, 1.0), 0.1593017578125);
    return pow((0.8359375 + (18.8515625 * p)) / (1.0 + (18.6875 * p)), 78.84375);
}

highp float hermite(highp float t, highp float ks, highp float maxLum)
{
    highp float t2 = t * t;
    highp float t3 = t2 * t;
    return (((((2.0 * t3) - (3.0 * t2)) + 1.0) * ks) + (((t3 - (2.0 * t2)) + t) * (1.0 - ks))) + ((((-2.0) * t3) + (3.0 * t2)) * maxLum);
}

highp float eetfInverse(highp float pq, highp vec4 e)
{
    if (e.y <= 0.0)
    {
        return pq;
    }
    highp float e2 = max((pq - e.x) / e.y, 0.0);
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
    highp float lo = 0.0;
    highp float hi = 1.0;
    for (int i = 0; i < 24; i++)
    {
        highp float t = 0.5 * (lo + hi);
        highp float param = t;
        highp float param_1 = e.w;
        highp float param_2 = e.z;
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

highp float eetfForward(highp float pq, highp vec4 e)
{
    if (e.y <= 0.0)
    {
        return pq;
    }
    highp float e1 = clamp((pq - e.x) / e.y, 0.0, 1.0);
    highp float e2 = e1;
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
        highp float param = (e1 - e.w) / (1.0 - e.w);
        highp float param_1 = e.w;
        highp float param_2 = e.z;
        e2 = hermite(param, param_1, param_2);
    }
    return (e2 * e.y) + e.x;
}

highp vec3 toneMapMaxRgb(highp vec3 l, highp vec4 e, bool _inverse)
{
    highp float m = max(l.x, max(l.y, l.z));
    if (m <= 0.0)
    {
        return max(l, vec3(0.0));
    }
    highp float param = m;
    highp float p = pqInverseEotf(param);
    highp float _1194;
    if (_inverse)
    {
        highp float param_1 = p;
        highp vec4 param_2 = e;
        _1194 = eetfInverse(param_1, param_2);
    }
    else
    {
        highp float param_3 = p;
        highp vec4 param_4 = e;
        _1194 = eetfForward(param_3, param_4);
    }
    highp float q = _1194;
    highp float param_5 = q;
    return l * (pqEotf(param_5) / m);
}

highp float srgbInverseEotf(inout highp float l)
{
    l = max(l, 0.0);
    highp float _189;
    if (l <= 0.003130800090730190277099609375)
    {
        _189 = 12.9200000762939453125 * l;
    }
    else
    {
        _189 = (1.05499994754791259765625 * pow(l, 0.4166666567325592041015625)) - 0.054999999701976776123046875;
    }
    return _189;
}

highp float bt1886InverseEotf(highp float l)
{
    return pow(max(l, 0.0), 0.4166666567325592041015625);
}

highp vec3 sdrEncode(int curve, highp vec3 l)
{
    highp vec3 _1366;
    if (curve == 2)
    {
        highp float param = l.x;
        highp float _1372 = srgbInverseEotf(param);
        highp float param_1 = l.y;
        highp float _1376 = srgbInverseEotf(param_1);
        highp float param_2 = l.z;
        highp float _1380 = srgbInverseEotf(param_2);
        _1366 = vec3(_1372, _1376, _1380);
    }
    else
    {
        highp float param_3 = l.x;
        highp float param_4 = l.y;
        highp float param_5 = l.z;
        _1366 = vec3(bt1886InverseEotf(param_3), bt1886InverseEotf(param_4), bt1886InverseEotf(param_5));
    }
    return _1366;
}

highp vec3 sdrDecode(int curve, highp vec3 v)
{
    highp vec3 _1401;
    if (curve == 2)
    {
        highp float param = v.x;
        highp float _1407 = srgbEotf(param);
        highp float param_1 = v.y;
        highp float _1411 = srgbEotf(param_1);
        highp float param_2 = v.z;
        highp float _1415 = srgbEotf(param_2);
        _1401 = vec3(_1407, _1411, _1415);
    }
    else
    {
        highp float param_3 = v.x;
        highp float param_4 = v.y;
        highp float param_5 = v.z;
        _1401 = vec3(bt1886Eotf(param_3), bt1886Eotf(param_4), bt1886Eotf(param_5));
    }
    return _1401;
}

highp vec3 hlgInverseOotf(highp vec3 fd, highp float peakNits)
{
    highp vec3 nits = fd * 10000.0;
    highp float yd = dot(vec3(0.2626999914646148681640625, 0.677999973297119140625, 0.0593000017106533050537109375), nits);
    if (yd <= 0.0)
    {
        return vec3(0.0);
    }
    highp float param = peakNits;
    highp float gamma = hlgSystemGamma(param);
    return nits * (pow(yd / peakNits, (1.0 - gamma) / gamma) / peakNits);
}

highp float hlgOetf(inout highp float e)
{
    e = max(e, 0.0);
    highp float _243;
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

highp vec3 encodeCurve(int curve, highp vec3 l, highp float white, highp float hlgPeak)
{
    if (curve == 1)
    {
        highp vec3 s = l / vec3(white);
        highp float param = s.x;
        highp float param_1 = s.y;
        highp float param_2 = s.z;
        return vec3(bt1886InverseEotf(param), bt1886InverseEotf(param_1), bt1886InverseEotf(param_2));
    }
    if (curve == 2)
    {
        highp vec3 s_1 = l / vec3(white);
        highp float param_3 = s_1.x;
        highp float _493 = srgbInverseEotf(param_3);
        highp float param_4 = s_1.y;
        highp float _497 = srgbInverseEotf(param_4);
        highp float param_5 = s_1.z;
        highp float _501 = srgbInverseEotf(param_5);
        return vec3(_493, _497, _501);
    }
    if (curve == 5)
    {
        return l / vec3(white);
    }
    if (curve == 3)
    {
        highp float param_6 = l.x;
        highp float param_7 = l.y;
        highp float param_8 = l.z;
        return vec3(pqInverseEotf(param_6), pqInverseEotf(param_7), pqInverseEotf(param_8));
    }
    if (curve == 4)
    {
        highp vec3 param_9 = l;
        highp float param_10 = hlgPeak;
        highp vec3 e = hlgInverseOotf(param_9, param_10);
        highp float param_11 = e.x;
        highp float _544 = hlgOetf(param_11);
        highp float param_12 = e.y;
        highp float _548 = hlgOetf(param_12);
        highp float param_13 = e.z;
        highp float _552 = hlgOetf(param_13);
        return vec3(_544, _548, _552);
    }
    return l;
}

highp vec3 applyColourStage(highp vec3 rgb, ColourStage c, highp sampler3D lut3, highp sampler2D lut1)
{
    if (c.stage.x > 0.5)
    {
        return clamp(rgb, vec3(0.0), vec3(1.0));
    }
    int decode = int(c.stage.y + 0.5);
    highp vec3 _1453;
    if (decode == 6)
    {
        highp vec3 param = rgb;
        highp float param_1 = c.nits.z;
        _1453 = appleLogToDisplay(param, param_1);
    }
    else
    {
        int param_2 = decode;
        highp vec3 param_3 = rgb;
        highp float param_4 = c.nits.x;
        highp float param_5 = c.nits.z;
        _1453 = decodeCurve(param_2, param_3, param_4, param_5);
    }
    highp vec3 l = _1453;
    int flags = int(c.stage.w + 0.5);
    int mode = int(c.modes.x + 0.5);
    highp float strength = clamp(c.nits.w, 0.0, 1.0);
    if (mode == 2)
    {
        int param_6 = int(c.modes.z + 0.5);
        highp vec3 param_7 = l;
        highp vec4 param_8 = c.sdr0;
        highp vec4 param_9 = c.sdr1;
        highp vec4 param_10 = c.sdr2;
        highp vec3 x = applyGamut(param_6, param_7, param_8, param_9, param_10) / vec3(0.0203000009059906005859375);
        ColourStage param_11 = c;
        highp vec3 param_12 = x;
        highp vec3 _1523 = sampleLut(param_11, param_12, lut3, lut1);
        x = mix(x, _1523, vec3(strength));
        l = max(x, vec3(0.0)) * 0.0203000009059906005859375;
    }
    else
    {
        if ((mode == 1) || (mode == 3))
        {
            highp vec3 _1542;
            if ((flags & 2) != 0)
            {
                highp vec3 param_13 = l;
                highp vec4 param_14 = c.eetf709;
                bool param_15 = false;
                _1542 = toneMapMaxRgb(param_13, param_14, param_15);
            }
            else
            {
                _1542 = l;
            }
            highp vec3 t = _1542;
            int param_16 = int(c.modes.z + 0.5);
            highp vec3 param_17 = t;
            highp vec4 param_18 = c.sdr0;
            highp vec4 param_19 = c.sdr1;
            highp vec4 param_20 = c.sdr2;
            highp vec3 s709 = applyGamut(param_16, param_17, param_18, param_19, param_20);
            int curve = int(c.modes.w + 0.5);
            int param_21 = curve;
            highp vec3 param_22 = s709 / vec3(0.0203000009059906005859375);
            highp vec3 base = clamp(sdrEncode(param_21, param_22), vec3(0.0), vec3(1.0));
            bvec3 _1596 = bvec3(mode == 1);
            highp vec3 lutIn = vec3(_1596.x ? base.x : rgb.x, _1596.y ? base.y : rgb.y, _1596.z ? base.z : rgb.z);
            ColourStage param_23 = c;
            highp vec3 param_24 = lutIn;
            highp vec3 _1604 = sampleLut(param_23, param_24, lut3, lut1);
            highp vec3 o = clamp(mix(base, _1604, vec3(strength)), vec3(0.0), vec3(1.0));
            int param_25 = curve;
            highp vec3 param_26 = o;
            l = sdrDecode(param_25, param_26) * 0.0203000009059906005859375;
            if ((flags & 4) != 0)
            {
                highp vec3 param_27 = l;
                highp vec4 param_28 = c.eetf709;
                bool param_29 = true;
                l = toneMapMaxRgb(param_27, param_28, param_29);
            }
        }
    }
    if ((flags & 1) != 0)
    {
        highp vec3 param_30 = l;
        highp vec4 param_31 = c.eetf;
        bool param_32 = false;
        l = toneMapMaxRgb(param_30, param_31, param_32);
    }
    int param_33 = int(c.modes.y + 0.5);
    highp vec3 param_34 = l;
    highp vec4 param_35 = c.gamut0;
    highp vec4 param_36 = c.gamut1;
    highp vec4 param_37 = c.gamut2;
    l = applyGamut(param_33, param_34, param_35, param_36, param_37);
    int param_38 = int(c.stage.z + 0.5);
    highp vec3 param_39 = l;
    highp float param_40 = c.nits.y;
    highp float param_41 = c.nits.z;
    return clamp(encodeCurve(param_38, param_39, param_40, param_41), vec3(0.0), vec3(1.0));
}

void main()
{
    highp vec4 s = texture(uSource, vUv);
    highp float _1695;
    if (u.flags.x > 0.5)
    {
        _1695 = s.w;
    }
    else
    {
        _1695 = 1.0;
    }
    highp float a = _1695;
    highp vec3 _1705;
    if (a > 0.0)
    {
        _1705 = s.xyz / vec3(a);
    }
    else
    {
        _1705 = vec3(0.0);
    }
    highp vec3 straight = _1705;
    highp vec3 param = straight;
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
    highp vec3 rgb = applyColourStage(param, param_1, uLut, uLut1d);
    oColor = vec4(rgb * a, a);
}

