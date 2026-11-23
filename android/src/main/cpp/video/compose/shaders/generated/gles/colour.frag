#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform ColourUniforms
{
    highp vec4 stage;
    highp vec4 nits;
    highp vec4 gamut0;
    highp vec4 gamut1;
    highp vec4 gamut2;
    highp vec4 lut;
    highp vec4 flags;
} u;

layout(std140) uniform PassUniforms
{
    highp vec4 target;
} rt;

uniform highp sampler2D uSource;
uniform highp sampler3D uLut;

in highp vec2 vUv;
layout(location = 0) out highp vec4 oColor;

highp float bt1886Eotf(highp float v)
{
    return pow(max(v, 0.0), 2.400000095367431640625);
}

highp float srgbEotf(inout highp float v)
{
    v = max(v, 0.0);
    highp float _103;
    if (v <= 0.040449999272823333740234375)
    {
        _103 = v / 12.9200000762939453125;
    }
    else
    {
        _103 = pow((v + 0.054999999701976776123046875) / 1.05499994754791259765625, 2.400000095367431640625);
    }
    return _103;
}

highp float pqEotf(highp float e)
{
    highp float p = pow(clamp(e, 0.0, 1.0), 0.0126833133399486541748046875);
    return pow(max(p - 0.8359375, 0.0) / (18.8515625 - (18.6875 * p)), 6.277394771575927734375);
}

highp float hlgInverseOetf(inout highp float v)
{
    v = max(v, 0.0);
    highp float _204;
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

highp float hlgSystemGamma(highp float peakNits)
{
    return 1.2000000476837158203125 + ((0.4199999868869781494140625 * log(peakNits / 1000.0)) / 2.302585124969482421875);
}

highp vec3 hlgOotf(highp vec3 e, highp float peakNits)
{
    highp float ys = dot(vec3(0.2626999914646148681640625, 0.677999973297119140625, 0.0593000017106533050537109375), e);
    highp float _243;
    if (ys > 0.0)
    {
        highp float param = peakNits;
        _243 = peakNits * pow(ys, hlgSystemGamma(param) - 1.0);
    }
    else
    {
        _243 = 0.0;
    }
    highp float k = _243;
    return e * (k / 10000.0);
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
        highp float _326 = srgbEotf(param_3);
        highp float param_4 = v.y;
        highp float _330 = srgbEotf(param_4);
        highp float param_5 = v.z;
        highp float _334 = srgbEotf(param_5);
        return vec3(_326, _330, _334) * white;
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
        highp float _375 = hlgInverseOetf(param_9);
        highp float param_10 = v.y;
        highp float _379 = hlgInverseOetf(param_10);
        highp float param_11 = v.z;
        highp float _383 = hlgInverseOetf(param_11);
        highp vec3 param_12 = vec3(_375, _379, _383);
        highp float param_13 = hlgPeak;
        return hlgOotf(param_12, param_13);
    }
    return v;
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

highp float bt1886InverseEotf(highp float l)
{
    return pow(max(l, 0.0), 0.4166666567325592041015625);
}

highp float srgbInverseEotf(inout highp float l)
{
    l = max(l, 0.0);
    highp float _124;
    if (l <= 0.003130800090730190277099609375)
    {
        _124 = 12.9200000762939453125 * l;
    }
    else
    {
        _124 = (1.05499994754791259765625 * pow(l, 0.4166666567325592041015625)) - 0.054999999701976776123046875;
    }
    return _124;
}

highp float pqInverseEotf(highp float y)
{
    highp float p = pow(clamp(y, 0.0, 1.0), 0.1593017578125);
    return pow((0.8359375 + (18.8515625 * p)) / (1.0 + (18.6875 * p)), 78.84375);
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
    highp float _178;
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
        highp float _428 = srgbInverseEotf(param_3);
        highp float param_4 = s_1.y;
        highp float _432 = srgbInverseEotf(param_4);
        highp float param_5 = s_1.z;
        highp float _436 = srgbInverseEotf(param_5);
        return vec3(_428, _432, _436);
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
        highp float _479 = hlgOetf(param_11);
        highp float param_12 = e.y;
        highp float _483 = hlgOetf(param_12);
        highp float param_13 = e.z;
        highp float _487 = hlgOetf(param_13);
        return vec3(_479, _483, _487);
    }
    return l;
}

highp vec3 applyColourStage(highp vec3 rgb, highp vec4 stage, highp vec4 nits, highp vec4 g0, highp vec4 g1, highp vec4 g2, highp vec4 lut, highp sampler3D lutTex)
{
    if (stage.x > 0.5)
    {
        return clamp(rgb, vec3(0.0), vec3(1.0));
    }
    int param = int(stage.y + 0.5);
    highp vec3 param_1 = rgb;
    highp float param_2 = nits.x;
    highp float param_3 = nits.z;
    highp vec3 l = decodeCurve(param, param_1, param_2, param_3);
    if (lut.x > 1.5)
    {
        highp vec3 param_4 = l;
        highp float param_5 = lut.x;
        l = mix(l, sampleLutTetrahedral(lutTex, param_4, param_5), vec3(nits.w));
    }
    if (stage.w < 0.5)
    {
        l = max(vec3(dot(g0.xyz, l), dot(g1.xyz, l), dot(g2.xyz, l)), vec3(0.0));
    }
    int param_6 = int(stage.z + 0.5);
    highp vec3 param_7 = l;
    highp float param_8 = nits.y;
    highp float param_9 = nits.z;
    return clamp(encodeCurve(param_6, param_7, param_8, param_9), vec3(0.0), vec3(1.0));
}

void main()
{
    highp vec4 s = texture(uSource, vUv);
    highp float _872;
    if (u.flags.x > 0.5)
    {
        _872 = s.w;
    }
    else
    {
        _872 = 1.0;
    }
    highp float a = _872;
    highp vec3 _882;
    if (a > 0.0)
    {
        _882 = s.xyz / vec3(a);
    }
    else
    {
        _882 = vec3(0.0);
    }
    highp vec3 straight = _882;
    highp vec3 param = straight;
    highp vec4 param_1 = u.stage;
    highp vec4 param_2 = u.nits;
    highp vec4 param_3 = u.gamut0;
    highp vec4 param_4 = u.gamut1;
    highp vec4 param_5 = u.gamut2;
    highp vec4 param_6 = u.lut;
    highp vec3 rgb = applyColourStage(param, param_1, param_2, param_3, param_4, param_5, param_6, uLut);
    oColor = vec4(rgb * a, a);
}

