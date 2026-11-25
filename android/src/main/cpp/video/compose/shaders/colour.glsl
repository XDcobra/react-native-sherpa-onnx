// Colour functions of the per-draw colour stage. The C++ reference is
// compose/ColorMath.cpp and compose/ColorStage.cpp (same formulas, double
// precision); the host tests pin the constants below to the C++ enums.
//
// Linear light is display light in cd/m2 / 10000 (PQ-normalised).

const int CURVE_IDENTITY = 0;
const int CURVE_BT1886 = 1;
const int CURVE_SRGB = 2;
const int CURVE_PQ = 3;
const int CURVE_HLG = 4;
const int CURVE_LINEAR = 5;
const int CURVE_APPLE_LOG = 6;

// ST 2084 / BT.2100 table 4.
const float PQ_M1 = 2610.0 / 16384.0;
const float PQ_M2 = 2523.0 / 4096.0 * 128.0;
const float PQ_C1 = 3424.0 / 4096.0;
const float PQ_C2 = 2413.0 / 4096.0 * 32.0;
const float PQ_C3 = 2392.0 / 4096.0 * 32.0;

// BT.2100 table 5.
const float HLG_A = 0.17883277;
const float HLG_B = 0.28466892;
const float HLG_C = 0.55991073;
const vec3 LUMA_2020 = vec3(0.2627, 0.6780, 0.0593);

float bt1886Eotf(float v) { return pow(max(v, 0.0), 2.4); }
float bt1886InverseEotf(float l) { return pow(max(l, 0.0), 1.0 / 2.4); }

float srgbEotf(float v) {
  v = max(v, 0.0);
  return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

float srgbInverseEotf(float l) {
  l = max(l, 0.0);
  return l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
}

// PQ signal -> cd/m2 / 10000.
float pqEotf(float e) {
  float p = pow(clamp(e, 0.0, 1.0), 1.0 / PQ_M2);
  return pow(max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}

// cd/m2 / 10000 -> PQ signal.
float pqInverseEotf(float y) {
  float p = pow(clamp(y, 0.0, 1.0), PQ_M1);
  return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2);
}

float hlgOetf(float e) {
  e = max(e, 0.0);
  return e <= 1.0 / 12.0 ? sqrt(3.0 * e) : HLG_A * log(12.0 * e - HLG_B) + HLG_C;
}

float hlgInverseOetf(float v) {
  v = max(v, 0.0);
  return v <= 0.5 ? v * v / 3.0 : (exp((v - HLG_C) / HLG_A) + HLG_B) / 12.0;
}

float hlgSystemGamma(float peakNits) { return 1.2 + 0.42 * log(peakNits / 1000.0) / log(10.0); }

// Scene light 0..1 -> display light (cd/m2 / 10000), BT.2100 OOTF, Lb = 0.
vec3 hlgOotf(vec3 e, float peakNits) {
  float ys = dot(LUMA_2020, e);
  float k = ys > 0.0 ? peakNits * pow(ys, hlgSystemGamma(peakNits) - 1.0) : 0.0;
  return e * (k / 10000.0);
}

vec3 hlgInverseOotf(vec3 fd, float peakNits) {
  vec3 nits = fd * 10000.0;
  float yd = dot(LUMA_2020, nits);
  if (yd <= 0.0) {
    return vec3(0.0);
  }
  float gamma = hlgSystemGamma(peakNits);
  return nits * (pow(yd / peakNits, (1.0 - gamma) / gamma) / peakNits);
}

// Encoded value -> linear light. `white`: display light of SDR 1.0 (/ 10000).
vec3 decodeCurve(int curve, vec3 v, float white, float hlgPeak) {
  if (curve == CURVE_BT1886) {
    return vec3(bt1886Eotf(v.r), bt1886Eotf(v.g), bt1886Eotf(v.b)) * white;
  }
  if (curve == CURVE_SRGB) {
    return vec3(srgbEotf(v.r), srgbEotf(v.g), srgbEotf(v.b)) * white;
  }
  if (curve == CURVE_LINEAR) {
    return v * white;
  }
  if (curve == CURVE_PQ) {
    return vec3(pqEotf(v.r), pqEotf(v.g), pqEotf(v.b));
  }
  if (curve == CURVE_HLG) {
    return hlgOotf(vec3(hlgInverseOetf(v.r), hlgInverseOetf(v.g), hlgInverseOetf(v.b)), hlgPeak);
  }
  return v;
}

vec3 encodeCurve(int curve, vec3 l, float white, float hlgPeak) {
  if (curve == CURVE_BT1886) {
    vec3 s = l / white;
    return vec3(bt1886InverseEotf(s.r), bt1886InverseEotf(s.g), bt1886InverseEotf(s.b));
  }
  if (curve == CURVE_SRGB) {
    vec3 s = l / white;
    return vec3(srgbInverseEotf(s.r), srgbInverseEotf(s.g), srgbInverseEotf(s.b));
  }
  if (curve == CURVE_LINEAR) {
    return l / white;
  }
  if (curve == CURVE_PQ) {
    return vec3(pqInverseEotf(l.r), pqInverseEotf(l.g), pqInverseEotf(l.b));
  }
  if (curve == CURVE_HLG) {
    vec3 e = hlgInverseOotf(l, hlgPeak);
    return vec3(hlgOetf(e.r), hlgOetf(e.g), hlgOetf(e.b));
  }
  return l;
}

// Tetrahedral interpolation in a size^3 LUT (RGBA16F 3D texture, red along
// x). Hardware trilinear filtering has low-precision weights and bands on
// 10-bit content, so the corners are fetched and weighted here.
vec3 sampleLutTetrahedral(sampler3D lut, vec3 rgb, float size) {
  vec3 p = clamp(rgb, 0.0, 1.0) * (size - 1.0);
  vec3 i0 = min(floor(p), vec3(size - 2.0));
  vec3 f = p - i0;
  ivec3 b = ivec3(i0);
  vec3 c000 = texelFetch(lut, b, 0).rgb;
  vec3 c111 = texelFetch(lut, b + ivec3(1, 1, 1), 0).rgb;
  vec3 ca;
  vec3 cb;
  vec4 w;  // weights of c000, ca, cb, c111
  if (f.r >= f.g) {
    if (f.g >= f.b) {
      ca = texelFetch(lut, b + ivec3(1, 0, 0), 0).rgb;
      cb = texelFetch(lut, b + ivec3(1, 1, 0), 0).rgb;
      w = vec4(1.0 - f.r, f.r - f.g, f.g - f.b, f.b);
    } else if (f.r >= f.b) {
      ca = texelFetch(lut, b + ivec3(1, 0, 0), 0).rgb;
      cb = texelFetch(lut, b + ivec3(1, 0, 1), 0).rgb;
      w = vec4(1.0 - f.r, f.r - f.b, f.b - f.g, f.g);
    } else {
      ca = texelFetch(lut, b + ivec3(0, 0, 1), 0).rgb;
      cb = texelFetch(lut, b + ivec3(1, 0, 1), 0).rgb;
      w = vec4(1.0 - f.b, f.b - f.r, f.r - f.g, f.g);
    }
  } else {
    if (f.b > f.g) {
      ca = texelFetch(lut, b + ivec3(0, 0, 1), 0).rgb;
      cb = texelFetch(lut, b + ivec3(0, 1, 1), 0).rgb;
      w = vec4(1.0 - f.b, f.b - f.g, f.g - f.r, f.r);
    } else if (f.b > f.r) {
      ca = texelFetch(lut, b + ivec3(0, 1, 0), 0).rgb;
      cb = texelFetch(lut, b + ivec3(0, 1, 1), 0).rgb;
      w = vec4(1.0 - f.g, f.g - f.b, f.b - f.r, f.r);
    } else {
      ca = texelFetch(lut, b + ivec3(0, 1, 0), 0).rgb;
      cb = texelFetch(lut, b + ivec3(1, 1, 0), 0).rgb;
      w = vec4(1.0 - f.g, f.g - f.r, f.r - f.b, f.b);
    }
  }
  return w.x * c000 + w.y * ca + w.z * cb + w.w * c111;
}

// A 1D LUT (RGBA16F 2D texture, LUT1D_ROW_WIDTH entries per row), linear
// interpolation per channel with exact fetches.
const int LUT1D_ROW_WIDTH = 256;

vec3 lut1dAt(sampler2D lut, int i) {
  return texelFetch(lut, ivec2(i % LUT1D_ROW_WIDTH, i / LUT1D_ROW_WIDTH), 0).rgb;
}

vec3 sampleLut1d(sampler2D lut, vec3 rgb, float size) {
  vec3 p = clamp(rgb, 0.0, 1.0) * (size - 1.0);
  vec3 i0 = min(floor(p), vec3(size - 2.0));
  vec3 f = p - i0;
  ivec3 i = ivec3(i0);
  float r = mix(lut1dAt(lut, i.r).r, lut1dAt(lut, i.r + 1).r, f.r);
  float g = mix(lut1dAt(lut, i.g).g, lut1dAt(lut, i.g + 1).g, f.g);
  float b = mix(lut1dAt(lut, i.b).b, lut1dAt(lut, i.b + 1).b, f.b);
  return vec3(r, g, b);
}

// Apple Log (Apple Log Profile white paper) -> scene reflectance.
const float AL_R0 = -0.05641088;
const float AL_RT = 0.01;
const float AL_C = 47.28711236;
const float AL_BETA = 0.00964052;
const float AL_GAMMA = 0.08550479;
const float AL_DELTA = 0.69336945;

float appleLogDecode(float p) {
  float pt = AL_C * (AL_RT - AL_R0) * (AL_RT - AL_R0);
  if (p >= pt) {
    return exp2((p - AL_DELTA) / AL_GAMMA) - AL_BETA;
  }
  if (p >= 0.0) {
    return sqrt(p / AL_C) + AL_R0;
  }
  return AL_R0;
}

// Apple Log -> display light: diffuse white at HLG reference white (scene
// light of HLG 75 %), then the HLG OOTF (ColorMath AppleLogToDisplayNits).
// Display light / 10000.
vec3 appleLogToDisplay(vec3 v, float hlgPeak) {
  vec3 scene = max(vec3(appleLogDecode(v.r), appleLogDecode(v.g), appleLogDecode(v.b)),
                   vec3(0.0)) * hlgInverseOetf(0.75);
  return hlgOotf(scene, hlgPeak);
}

// BT.2390 EETF on a PQ signal; e = (source black PQ, span, maxLum, KS) with the
// source black and span in PQ and maxLum / KS normalised to the span
// (ColorMath Bt2390Eetf, target black 0).
float hermite(float t, float ks, float maxLum) {
  float t2 = t * t;
  float t3 = t2 * t;
  return (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) +
         (-2.0 * t3 + 3.0 * t2) * maxLum;
}

float eetfForward(float pq, vec4 e) {
  if (e.y <= 0.0) {
    return pq;
  }
  float e1 = clamp((pq - e.x) / e.y, 0.0, 1.0);
  float e2 = e1;
  if (e1 >= e.w && e.w < 1.0) {
    e2 = hermite((e1 - e.w) / (1.0 - e.w), e.w, e.z);
  }
  return e2 * e.y + e.x;
}

const int EETF_INVERSE_STEPS = 24;

float eetfInverse(float pq, vec4 e) {
  if (e.y <= 0.0) {
    return pq;
  }
  float e2 = max((pq - e.x) / e.y, 0.0);
  if (e2 < e.w || e.w >= 1.0) {
    return e2 * e.y + e.x;
  }
  if (e2 >= e.z) {
    return e.y + e.x;
  }
  float lo = 0.0;
  float hi = 1.0;
  for (int i = 0; i < EETF_INVERSE_STEPS; ++i) {
    float t = 0.5 * (lo + hi);
    if (hermite(t, e.w, e.z) < e2) {
      lo = t;
    } else {
      hi = t;
    }
  }
  return (e.w + 0.5 * (lo + hi) * (1.0 - e.w)) * e.y + e.x;
}

// Tone map on the largest channel (ColorMath ToneMapMaxRgb), linear light / 10000.
vec3 toneMapMaxRgb(vec3 l, vec4 e, bool inverse) {
  float m = max(l.r, max(l.g, l.b));
  if (m <= 0.0) {
    return max(l, vec3(0.0));
  }
  float p = pqInverseEotf(m);
  float q = inverse ? eetfInverse(p, e) : eetfForward(p, e);
  return l * (pqEotf(q) / m);
}

const int GAMUT_IDENTITY = 0;
const int GAMUT_MATRIX = 1;
const int GAMUT_COMPRESS = 2;
const float GAMUT_KNEE = 0.8;

// Gamut step: rows r0..r2 (w: the target's luma weights), ColorMath CompressToGamut.
vec3 applyGamut(int mode, vec3 l, vec4 r0, vec4 r1, vec4 r2) {
  if (mode == GAMUT_IDENTITY) {
    return l;
  }
  vec3 m = vec3(dot(r0.xyz, l), dot(r1.xyz, l), dot(r2.xyz, l));
  if (mode == GAMUT_MATRIX) {
    return max(m, vec3(0.0));
  }
  float y = dot(vec3(r0.w, r1.w, r2.w), m);
  if (y <= 0.0) {
    return vec3(0.0);
  }
  vec3 d = (vec3(y) - m) / y;
  float reach = max(d.r, max(d.g, d.b));
  if (reach <= GAMUT_KNEE) {
    return m;
  }
  float over = reach - GAMUT_KNEE;
  float compressed = GAMUT_KNEE + over / (1.0 + over / (1.0 - GAMUT_KNEE));
  return max(vec3(y) - (vec3(y) - m) * (compressed / reach), vec3(0.0));
}

const int LUT_NONE = 0;
const int LUT_REC709 = 1;
const int LUT_LINEAR = 2;
const int LUT_SIGNAL = 3;

#include "colour_stage.glsl"

vec3 sampleLut(ColourStage c, vec3 v, sampler3D lut3, sampler2D lut1) {
  if (c.lut.y > 1.5) {
    v = sampleLut1d(lut1, (v - c.lutMin1.xyz) / (c.lutMax1.xyz - c.lutMin1.xyz), c.lut.y);
  }
  if (c.lut.x > 1.5) {
    v = sampleLutTetrahedral(lut3, (v - c.lutMin3.xyz) / (c.lutMax3.xyz - c.lutMin3.xyz), c.lut.x);
  }
  return v;
}

vec3 sdrEncode(int curve, vec3 l) {
  return curve == CURVE_SRGB ? vec3(srgbInverseEotf(l.r), srgbInverseEotf(l.g), srgbInverseEotf(l.b))
                             : vec3(bt1886InverseEotf(l.r), bt1886InverseEotf(l.g),
                                    bt1886InverseEotf(l.b));
}

vec3 sdrDecode(int curve, vec3 v) {
  return curve == CURVE_SRGB ? vec3(srgbEotf(v.r), srgbEotf(v.g), srgbEotf(v.b))
                             : vec3(bt1886Eotf(v.r), bt1886Eotf(v.g), bt1886Eotf(v.b));
}

const float REFERENCE_WHITE = 203.0 / 10000.0;

// The colour stage (ColorStageDesc, ColorStage.cpp EvaluateColorStage): decode,
// LUT in its input space, tone map, gamut, encode.
vec3 applyColourStage(vec3 rgb, ColourStage c, sampler3D lut3, sampler2D lut1) {
  if (c.stage.x > 0.5) {
    return clamp(rgb, 0.0, 1.0);
  }
  int decode = int(c.stage.y + 0.5);
  vec3 l = decode == CURVE_APPLE_LOG ? appleLogToDisplay(rgb, c.nits.z)
                                     : decodeCurve(decode, rgb, c.nits.x, c.nits.z);
  int flags = int(c.stage.w + 0.5);
  int mode = int(c.modes.x + 0.5);
  float strength = clamp(c.nits.w, 0.0, 1.0);
  if (mode == LUT_LINEAR) {
    vec3 x = applyGamut(int(c.modes.z + 0.5), l, c.sdr0, c.sdr1, c.sdr2) / REFERENCE_WHITE;
    x = mix(x, sampleLut(c, x, lut3, lut1), strength);
    l = max(x, vec3(0.0)) * REFERENCE_WHITE;
  } else if (mode == LUT_REC709 || mode == LUT_SIGNAL) {
    vec3 t = (flags & 2) != 0 ? toneMapMaxRgb(l, c.eetf709, false) : l;
    vec3 s709 = applyGamut(int(c.modes.z + 0.5), t, c.sdr0, c.sdr1, c.sdr2);
    int curve = int(c.modes.w + 0.5);
    vec3 base = clamp(sdrEncode(curve, s709 / REFERENCE_WHITE), 0.0, 1.0);
    vec3 lutIn = mode == LUT_REC709 ? base : rgb;
    vec3 o = clamp(mix(base, sampleLut(c, lutIn, lut3, lut1), strength), 0.0, 1.0);
    l = sdrDecode(curve, o) * REFERENCE_WHITE;
    if ((flags & 4) != 0) {
      l = toneMapMaxRgb(l, c.eetf709, true);
    }
  }
  if ((flags & 1) != 0) {
    l = toneMapMaxRgb(l, c.eetf, false);
  }
  l = applyGamut(int(c.modes.y + 0.5), l, c.gamut0, c.gamut1, c.gamut2);
  return clamp(encodeCurve(int(c.stage.z + 0.5), l, c.nits.y, c.nits.z), 0.0, 1.0);
}
