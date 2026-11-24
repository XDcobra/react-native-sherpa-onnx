#include "compose/ColorStage.h"

#include <algorithm>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

constexpr double kPqMaxNits = 10000.0;

double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

/** Resolves "unspecified" primaries the way the pipeline treats them. */
int ResolvePrimaries(int primaries, ColorMatrix matrix) {
  if (primaries != h273::kUnspecified) {
    return primaries;
  }
  return matrix == ColorMatrix::Bt2020 ? h273::kPrimariesBt2020
                                       : h273::kPrimariesBt709;
}

int ResolveTransfer(int transfer) {
  return transfer != h273::kUnspecified ? transfer : h273::kTransferBt709;
}

/** Linear display light (cd/m2 / 10000) of one encoded value. */
Vec3 Decode(const ColorStageDesc& s, const Vec3& v) {
  const double white = s.decodeWhiteNits / kPqMaxNits;
  switch (s.decode) {
    case Curve::Bt1886:
      return {Bt1886Eotf(v[0]) * white, Bt1886Eotf(v[1]) * white,
              Bt1886Eotf(v[2]) * white};
    case Curve::Srgb:
      return {SrgbEotf(v[0]) * white, SrgbEotf(v[1]) * white, SrgbEotf(v[2]) * white};
    case Curve::Linear:
      return {v[0] * white, v[1] * white, v[2] * white};
    case Curve::Pq:
      return {PqEotf(v[0]) / kPqMaxNits, PqEotf(v[1]) / kPqMaxNits,
              PqEotf(v[2]) / kPqMaxNits};
    case Curve::Hlg: {
      const Vec3 nits = HlgEotf(v, s.hlgPeakNits);
      return {nits[0] / kPqMaxNits, nits[1] / kPqMaxNits, nits[2] / kPqMaxNits};
    }
    case Curve::Identity:
    default:
      return v;
  }
}

Vec3 Encode(const ColorStageDesc& s, const Vec3& l) {
  const double white = s.encodeWhiteNits / kPqMaxNits;
  switch (s.encode) {
    case Curve::Bt1886:
      return {Bt1886InverseEotf(l[0] / white), Bt1886InverseEotf(l[1] / white),
              Bt1886InverseEotf(l[2] / white)};
    case Curve::Srgb:
      return {SrgbInverseEotf(l[0] / white), SrgbInverseEotf(l[1] / white),
              SrgbInverseEotf(l[2] / white)};
    case Curve::Linear:
      return {l[0] / white, l[1] / white, l[2] / white};
    case Curve::Pq:
      return {PqInverseEotf(l[0] * kPqMaxNits), PqInverseEotf(l[1] * kPqMaxNits),
              PqInverseEotf(l[2] * kPqMaxNits)};
    case Curve::Hlg:
      return HlgInverseEotf({l[0] * kPqMaxNits, l[1] * kPqMaxNits, l[2] * kPqMaxNits},
                            s.hlgPeakNits);
    case Curve::Identity:
    default:
      return l;
  }
}

/** The SDR curve a source is decoded (and an SDR output encoded) with. */
Curve SdrCurve(const SourceColor& s) {
  return s.transfer == h273::kTransferSrgb ? Curve::Srgb : Curve::Bt1886;
}

Status Unsupported(const std::string& what) {
  return Status::Fail(kErrInvalidArgument, "colour: " + what + " is not supported yet");
}

}  // namespace

TransferFamily FamilyOfTransfer(int t) {
  switch (t) {
    case h273::kTransferBt709:
    case h273::kUnspecified:
    case h273::kTransferBt601:
    case h273::kTransferSmpte240:
    case h273::kTransferSrgb:
    case h273::kTransferBt2020_10:
    case h273::kTransferBt2020_12:
      return TransferFamily::Sdr;
    case h273::kTransferLinear:
      return TransferFamily::Linear;
    case h273::kTransferPq:
      return TransferFamily::Pq;
    case h273::kTransferHlg:
      return TransferFamily::Hlg;
    default:
      return TransferFamily::Unsupported;
  }
}

Status BuildColorStage(const SourceColor& source, const OutputColor& output,
                       const ColorOps& ops, ColorStageDesc* out) {
  *out = ColorStageDesc{};
  out->ops = ops;
  out->hlgPeakNits = output.hlgPeakNits > 0 ? output.hlgPeakNits : kHlgNominalPeakNits;
  // E25 (P9): Log curves, LUTs and tone mapping get their stage there.
  if (source.log != LogCurve::None || ops.logDecode != LogCurve::None) {
    return Unsupported("Log decoding");
  }
  if (ops.lut.enabled) {
    return Unsupported("a 3D LUT");
  }
  if (ops.toneMap != ToneMap::None) {
    return Unsupported("tone mapping");
  }
  const TransferFamily from = FamilyOfTransfer(source.transfer);
  const TransferFamily to = FamilyOfTransfer(output.transfer);
  if (from == TransferFamily::Unsupported) {
    return Unsupported("source transfer " + std::to_string(source.transfer));
  }
  if (to == TransferFamily::Unsupported) {
    return Unsupported("output transfer " + std::to_string(output.transfer));
  }
  const bool fromHdr = from == TransferFamily::Pq || from == TransferFamily::Hlg;
  const bool toHdr = to == TransferFamily::Pq || to == TransferFamily::Hlg;
  if (fromHdr && !toHdr) {
    return Unsupported("HDR to SDR (tone mapping)");
  }
  Mat3 gamut;
  if (!SameGamutClass(source.primaries, output.primaries)) {
    if (!GamutMatrix(source.primaries, output.primaries, &gamut)) {
      return Unsupported("primaries " + std::to_string(source.primaries) + " -> " +
                         std::to_string(output.primaries));
    }
  } else {
    gamut = Identity3();
  }
  const bool sameGamut = IsIdentity(gamut);
  if (from == to && sameGamut) {
    // SDR on SDR (BT.709 / BT.601 / sRGB curves alike), PQ on PQ, HLG on HLG,
    // linear on linear: the encoded values pass through.
    return Status::Ok();
  }
  out->identity = false;
  out->gamut = gamut;
  out->gamutIdentity = sameGamut;
  out->decodeWhiteNits = kBt2408ReferenceWhiteNits;
  out->encodeWhiteNits = kBt2408ReferenceWhiteNits;
  switch (from) {
    case TransferFamily::Sdr:
      out->decode = SdrCurve(source);
      break;
    case TransferFamily::Linear:
      out->decode = Curve::Linear;
      break;
    case TransferFamily::Pq:
      out->decode = Curve::Pq;
      break;
    case TransferFamily::Hlg:
    default:
      out->decode = Curve::Hlg;
      break;
  }
  switch (to) {
    case TransferFamily::Sdr:
      // SDR on SDR with another gamut: the same curve on both sides, so only
      // the gamut changes (no BT.1886 / sRGB tone shift).
      out->encode = from == TransferFamily::Sdr ? out->decode : Curve::Bt1886;
      break;
    case TransferFamily::Linear:
      out->encode = Curve::Linear;
      break;
    case TransferFamily::Pq:
      out->encode = Curve::Pq;
      break;
    case TransferFamily::Hlg:
    default:
      out->encode = Curve::Hlg;
      break;
  }
  return Status::Ok();
}

Vec3 EvaluateColorStage(const ColorStageDesc& stage, const Vec3& rgb) {
  if (stage.identity) {
    return {Clamp01(rgb[0]), Clamp01(rgb[1]), Clamp01(rgb[2])};
  }
  Vec3 l = Decode(stage, rgb);
  if (!stage.gamutIdentity) {
    l = Multiply(stage.gamut, l);
    // Out-of-gamut colours clip (P9 adds soft gamut compression).
    for (double& c : l) {
      c = std::max(c, 0.0);
    }
  }
  const Vec3 e = Encode(stage, l);
  return {Clamp01(e[0]), Clamp01(e[1]), Clamp01(e[2])};
}

Status EncodeGraphicsColor(const Vec3& srgb, const OutputColor& output, Vec3* out) {
  ColorStageDesc stage;
  auto st = BuildColorStage(ImageSourceColor(), output, {}, &stage);
  if (!st.ok) {
    return st;
  }
  *out = EvaluateColorStage(stage, srgb);
  return Status::Ok();
}

SourceColor SourceColorForTrack(const VideoTrackInfo& track, ColorRange pixelRange) {
  SourceColor s;
  s.primaries = ResolvePrimaries(track.color.primaries, track.matrix);
  s.transfer = ResolveTransfer(track.color.transfer);
  // The matrix the pipeline converts with (inferred from the size when the
  // stream says none), the range the decoder delivers.
  s.matrix = MatrixCode(track.matrix);
  s.range = pixelRange;
  // Today's decoded frames are 8-bit NV12 (10-bit sources are narrowed by
  // the decoder); the frame binding gives the real plane format per frame.
  s.bitDepth = 8;
  s.layout = PlaneLayout::Unorm8;
  s.siting = ChromaSiting::Left;
  return s;
}

OutputColor OutputColorForExport(const VideoTrackInfo& track, ColorRange pixelRange,
                                 bool decoderKeepsHdrTransfer) {
  const SourceColor src = SourceColorForTrack(track, pixelRange);
  OutputColor o;
  o.tag = ExportColorDescription(track, pixelRange, decoderKeepsHdrTransfer);
  // The pixels keep the source's primaries, curve and matrix; the tag may say
  // less (unspecified fields, a dropped HDR curve), never something else.
  o.primaries = src.primaries;
  o.transfer = src.transfer;
  o.matrix = src.matrix;
  o.range = pixelRange;
  o.bitDepth = 8;
  o.siting = ChromaSiting::Left;
  return o;
}

void CompleteOutputTag(OutputColor* out) {
  ColorDescription& t = out->tag;
  if (t.matrix == h273::kUnspecified) {
    t.matrix = out->matrix;
  }
  if (t.primaries == h273::kUnspecified) {
    switch (t.matrix) {
      case h273::kMatrixBt470bg:
        t.primaries = h273::kPrimariesBt601_625;
        break;
      case h273::kMatrixBt601:
        t.primaries = h273::kPrimariesBt601_525;
        break;
      case h273::kMatrixBt2020Ncl:
      case h273::kMatrixBt2020Cl:
        t.primaries = h273::kPrimariesBt2020;
        break;
      default:
        t.primaries = h273::kPrimariesBt709;
        break;
    }
  }
  if (t.transfer == h273::kUnspecified) {
    t.transfer = (t.matrix == h273::kMatrixBt601 || t.matrix == h273::kMatrixBt470bg)
                     ? h273::kTransferBt601
                     : h273::kTransferBt709;
  }
  if (t.range == 0) {
    t.range = out->range == ColorRange::Full ? 2 : 1;
  }
}

SourceColor ImageSourceColor() {
  SourceColor s;
  s.primaries = h273::kPrimariesBt709;
  s.transfer = h273::kTransferSrgb;
  s.matrix = h273::kMatrixRgb;
  s.range = ColorRange::Full;
  s.bitDepth = 8;
  s.layout = PlaneLayout::Unorm8;
  s.graphics = true;
  return s;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
