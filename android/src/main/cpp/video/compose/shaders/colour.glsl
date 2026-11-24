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

// The colour stage (ColorStageDesc): decode, operations, gamut, encode.
//   stage: x identity (1), y decode curve, z encode curve, w gamut identity (1)
//   nits:  x decode white, y encode white (cd/m2 / 10000), z HLG peak, w LUT strength
//   g0..g2: gamut matrix rows; lut: x LUT size (0 = none)
// TODO(P9, E25): tone mapping (BT.2390 EETF), Log decode and the LUT's input
// space conversions go into the operations step.
vec3 applyColourStage(vec3 rgb, vec4 stage, vec4 nits, vec4 g0, vec4 g1, vec4 g2,
                      vec4 lut, sampler3D lutTex) {
  if (stage.x > 0.5) {
    return clamp(rgb, 0.0, 1.0);
  }
  vec3 l = decodeCurve(int(stage.y + 0.5), rgb, nits.x, nits.z);
  if (lut.x > 1.5) {
    l = mix(l, sampleLutTetrahedral(lutTex, l, lut.x), nits.w);
  }
  if (stage.w < 0.5) {
    l = max(vec3(dot(g0.xyz, l), dot(g1.xyz, l), dot(g2.xyz, l)), vec3(0.0));
  }
  return clamp(encodeCurve(int(stage.z + 0.5), l, nits.y, nits.z), 0.0, 1.0);
}
