#include "compose/ShaderUniforms.h"

#include <cmath>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

void Set(float* v, double a, double b, double c, double d) {
  v[0] = static_cast<float>(a);
  v[1] = static_cast<float>(b);
  v[2] = static_cast<float>(c);
  v[3] = static_cast<float>(d);
}

void Row(float* v, const Mat3& m, int r) { Set(v, m[r * 3], m[r * 3 + 1], m[r * 3 + 2], 0); }

}  // namespace

int MaskCode(MaskShape shape) {
  switch (shape) {
    case MaskShape::Rect:
      return 1;
    case MaskShape::Rounded:
      return 2;
    case MaskShape::Circle:
      return 3;
    case MaskShape::None:
    default:
      return 0;
  }
}

PassUniforms PackPass(int width, int height, bool flipY) {
  PassUniforms u{};
  Set(u.target, width, height, flipY ? -1.0 : 1.0, 0);
  return u;
}

ColourStageUniforms PackColourStage(const ColorStageDesc& s) {
  ColourStageUniforms u{};
  Set(u.stage, s.identity ? 1 : 0, static_cast<int>(s.decode), static_cast<int>(s.encode),
      s.gamutIdentity ? 1 : 0);
  Set(u.nits, s.decodeWhiteNits / 10000.0, s.encodeWhiteNits / 10000.0, s.hlgPeakNits,
      s.ops.lut.enabled ? s.ops.lut.strength : 0.0);
  Row(u.gamut0, s.gamut, 0);
  Row(u.gamut1, s.gamut, 1);
  Row(u.gamut2, s.gamut, 2);
  Set(u.lut, s.ops.lut.enabled ? s.ops.lut.size : 0, 0, 0, 0);
  return u;
}

DrawUniforms PackDraw(const Draw& d, int canvasWidth, int canvasHeight, bool flipY,
                      bool fragmentYUp) {
  DrawUniforms u{};
  Set(u.target, canvasWidth, canvasHeight, flipY ? -1.0 : 1.0, fragmentYUp ? 1.0 : 0.0);
  const double h = ResolvedHeight(d.dst, d.srcRect);
  Set(u.box, d.dst.cx, d.dst.cy, d.dst.width / 2.0, h / 2.0);
  const double a = d.dst.rotationDeg * M_PI / 180.0;
  const double expand = d.mask.shape == MaskShape::None ? 0.0
                        : d.mask.feather > 0            ? d.mask.feather
                                                        : 1.0;
  Set(u.rot, std::cos(a), std::sin(a), d.dst.mirror ? -1.0 : 1.0, expand);
  const double sw = d.source.width > 0 ? d.source.width : 1;
  const double sh = d.source.height > 0 ? d.source.height : 1;
  Set(u.src, d.srcRect.x / sw, d.srcRect.y / sh, d.srcRect.w / sw, d.srcRect.h / sh);
  Set(u.mask, MaskCode(d.mask.shape), d.mask.cornerRadius,
      d.mask.feather > 0 ? d.mask.feather : 1.0, d.opacity);
  const Rgba& bc = d.border.color;
  Set(u.borderColor, bc.r, bc.g, bc.b, bc.a);
  Set(u.border, d.border.width, d.source.alpha == AlphaMode::Premultiplied ? 1 : 0, 0, 0);
  u.colour = PackColourStage(d.colour);
  return u;
}

YuvUniforms PackYuvToRgb(const YuvToRgbParams& p, int lumaWidth, int lumaHeight) {
  YuvUniforms u{};
  Row(u.m0, p.m, 0);
  Row(u.m1, p.m, 1);
  Row(u.m2, p.m, 2);
  Set(u.scale, p.scale[0], p.scale[1], p.scale[2], 0);
  Set(u.bias, p.bias[0], p.bias[1], p.bias[2], 0);
  Set(u.chroma, p.chromaOffset[0], p.chromaOffset[1], (lumaWidth + 1) / 2,
      (lumaHeight + 1) / 2);
  Set(u.luma, lumaWidth, lumaHeight, 0, 0);
  return u;
}

OutputUniforms PackToOutput(const RgbToYuvParams& p, int canvasWidth, int canvasHeight) {
  OutputUniforms u{};
  Row(u.m0, p.m, 0);
  Row(u.m1, p.m, 1);
  Row(u.m2, p.m, 2);
  Set(u.scale, p.scale[0], p.scale[1], p.scale[2], 0);
  Set(u.bias, p.bias[0], p.bias[1], p.bias[2], 0);
  Set(u.chroma, p.chromaOffset[0], p.chromaOffset[1], canvasWidth, canvasHeight);
  return u;
}

OutputUniforms PackToOutputRgba(const Mat3& compensation, const Vec3& bias) {
  OutputUniforms u{};
  Row(u.m0, compensation, 0);
  Row(u.m1, compensation, 1);
  Row(u.m2, compensation, 2);
  Set(u.scale, 1, 1, 1, 0);
  Set(u.bias, bias[0], bias[1], bias[2], 0);
  return u;
}

ExternalUniforms PackExternal(const float transform[16], const Mat3& undo, const Vec3& undoBias) {
  ExternalUniforms u{};
  for (int i = 0; i < 16; ++i) {
    u.texTransform[i] = transform[i];
  }
  Row(u.undo0, undo, 0);
  Row(u.undo1, undo, 1);
  Row(u.undo2, undo, 2);
  Set(u.undoBias, undoBias[0], undoBias[1], undoBias[2], 0);
  return u;
}

namespace {

/**
 * `chroma.xy`: the shift in vUv units; `chroma.zw`: the largest vUv chroma is
 * read at. The driver's own siting is the shift plus the stream's (left: 0,
 * centre: 0.5 luma px), so its last chroma sample of the crop sits at
 * W - 1.5 + s; reading beyond it would mix in the buffer's padding.
 */
void SetChromaShift(ExternalUniforms* u, double shiftX, double shiftY, int width, int height) {
  double sx = 0, sy = 0, maxX = 1, maxY = 1;
  if (width > 0 && shiftX != 0) {
    sx = shiftX / width;
    maxX = (width - 1.5 + shiftX) / width;
  }
  if (height > 0 && shiftY != 0) {
    sy = shiftY / height;
    maxY = (height - 1.0 + shiftY) / height;
  }
  Set(u->chroma, sx, sy, maxX, maxY);
}

}  // namespace

ExternalUniforms PackExternalYuv(const float transform[16], const YuvToRgbParams& p, int width,
                                 int height) {
  ExternalUniforms u = PackExternal(transform, Identity3(), {0, 0, 0});
  Row(u.m0, p.m, 0);
  Row(u.m1, p.m, 1);
  Row(u.m2, p.m, 2);
  Set(u.scale, p.scale[0], p.scale[1], p.scale[2], 0);
  Set(u.bias, p.bias[0], p.bias[1], p.bias[2], 0);
  // chromaOffset is in chroma texels: 2 luma px each. The driver's own siting
  // is the shift plus the stream's (left: 0, centre: 0.5 luma px), so its
  // last chroma sample of the crop sits at W - 1.5 + s.
  SetChromaShift(&u, 2.0 * p.chromaOffset[0], 2.0 * p.chromaOffset[1], width, height);
  return u;
}

ExternalUniforms PackExternalShifted(const float transform[16], const AffineMap& toCodes,
                                     const AffineMap& stream, double shiftX, double shiftY,
                                     int width, int height) {
  if (shiftX == 0 && shiftY == 0) {
    const AffineMap undo = Compose(stream, toCodes);
    return PackExternal(transform, undo.m, undo.bias);
  }
  ExternalUniforms u = PackExternal(transform, toCodes.m, toCodes.bias);
  Row(u.m0, stream.m, 0);
  Row(u.m1, stream.m, 1);
  Row(u.m2, stream.m, 2);
  Set(u.scale, 1, 1, 1, 0);
  Set(u.bias, stream.bias[0], stream.bias[1], stream.bias[2], 0);
  SetChromaShift(&u, shiftX, shiftY, width, height);
  return u;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
