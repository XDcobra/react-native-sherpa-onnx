#include "compose/ColorStage.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

constexpr double kPqMaxNits = 10000.0;
constexpr double kDefaultPqPeakNits = 1000.0;

double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
Vec3 Clamp01(const Vec3& v) { return {Clamp01(v[0]), Clamp01(v[1]), Clamp01(v[2])}; }
Vec3 Scale(const Vec3& v, double k) { return {v[0] * k, v[1] * k, v[2] * k}; }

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

double ApplyCurve(Curve c, double v, bool inverse) {
  switch (c) {
    case Curve::Bt1886:
      return inverse ? Bt1886InverseEotf(v) : Bt1886Eotf(v);
    case Curve::Srgb:
      return inverse ? SrgbInverseEotf(v) : SrgbEotf(v);
    default:
      return v;
  }
}

/** Linear display light (cd/m2 / 10000) of one encoded value. */
Vec3 Decode(const ColorStageDesc& s, const Vec3& v) {
  const double white = s.decodeWhiteNits / kPqMaxNits;
  switch (s.decode) {
    case Curve::Bt1886:
    case Curve::Srgb:
      return {ApplyCurve(s.decode, v[0], false) * white, ApplyCurve(s.decode, v[1], false) * white,
              ApplyCurve(s.decode, v[2], false) * white};
    case Curve::Linear:
      return Scale(v, white);
    case Curve::Pq:
      return {PqEotf(v[0]) / kPqMaxNits, PqEotf(v[1]) / kPqMaxNits, PqEotf(v[2]) / kPqMaxNits};
    case Curve::Hlg:
      return Scale(HlgEotf(v, s.hlgPeakNits), 1.0 / kPqMaxNits);
    case Curve::AppleLog:
      return Scale(AppleLogToDisplayNits(v, s.hlgPeakNits), 1.0 / kPqMaxNits);
    case Curve::Identity:
    default:
      return v;
  }
}

Vec3 Encode(const ColorStageDesc& s, const Vec3& l) {
  const double white = s.encodeWhiteNits / kPqMaxNits;
  switch (s.encode) {
    case Curve::Bt1886:
    case Curve::Srgb:
      return {ApplyCurve(s.encode, l[0] / white, true), ApplyCurve(s.encode, l[1] / white, true),
              ApplyCurve(s.encode, l[2] / white, true)};
    case Curve::Linear:
      return Scale(l, 1.0 / white);
    case Curve::Pq:
      return {PqInverseEotf(l[0] * kPqMaxNits), PqInverseEotf(l[1] * kPqMaxNits),
              PqInverseEotf(l[2] * kPqMaxNits)};
    case Curve::Hlg:
      return HlgInverseEotf(Scale(l, kPqMaxNits), s.hlgPeakNits);
    case Curve::Identity:
    default:
      return l;
  }
}

Vec3 ApplyGamut(const GamutStep& g, const Vec3& l) {
  switch (g.mode) {
    case GamutMode::Matrix: {
      const Vec3 m = Multiply(g.m, l);
      return {std::max(m[0], 0.0), std::max(m[1], 0.0), std::max(m[2], 0.0)};
    }
    case GamutMode::Compress:
      return CompressToGamut(Multiply(g.m, l), g.luma);
    case GamutMode::Identity:
    default:
      return l;
  }
}

/** Tone mapping on linear light in cd/m2 / 10000. */
Vec3 ToneMap(const Vec3& l, const EetfParams& p, bool inverse) {
  const Vec3 nits = Scale(l, kPqMaxNits);
  const Vec3 m = inverse ? InverseToneMapMaxRgb(nits, p) : ToneMapMaxRgb(nits, p);
  return Scale(m, 1.0 / kPqMaxNits);
}

/** The SDR curve a source is decoded (and an SDR output encoded) with. */
Curve SdrCurve(const SourceColor& s) {
  return s.transfer == h273::kTransferSrgb ? Curve::Srgb : Curve::Bt1886;
}

Status Invalid(const std::string& what) {
  return Status::Fail(kErrInvalidArgument, "colour: " + what);
}

/** The gamut step from `from` to `to`: identity within one class, else the matrix. */
Status MakeGamut(int from, int to, GamutStep* out) {
  *out = GamutStep{};
  if (SameGamutClass(from, to)) {
    return Status::Ok();
  }
  Mat3 m;
  if (!GamutMatrix(from, to, &m)) {
    return Invalid("primaries " + std::to_string(from) + " -> " + std::to_string(to) +
                   " are not supported");
  }
  if (IsIdentity(m)) {
    return Status::Ok();
  }
  out->m = m;
  out->luma = LumaOfPrimaries(to);
  // Compression where the target is smaller: some colour of the source gamut
  // lands outside (a negative channel for the source's own primaries).
  bool smaller = false;
  for (int i = 0; i < 9; ++i) {
    if (m[i] < -1e-9) smaller = true;
  }
  out->mode = smaller ? GamutMode::Compress : GamutMode::Matrix;
  return Status::Ok();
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

bool IsHdrSource(const SourceColor& s) {
  if (s.log == LogCurve::AppleLog) return true;
  const TransferFamily f = FamilyOfTransfer(s.transfer);
  return f == TransferFamily::Pq || f == TransferFamily::Hlg;
}

double SourcePeakNits(const SourceColor& s, const OutputColor& output) {
  const double hlgPeak = output.hlgPeakNits > 0 ? output.hlgPeakNits : kHlgNominalPeakNits;
  if (s.log == LogCurve::AppleLog) {
    return AppleLogToDisplayNits({1, 1, 1}, hlgPeak)[0];
  }
  switch (FamilyOfTransfer(s.transfer)) {
    case TransferFamily::Pq:
      return s.peakNits > 0 ? std::min(s.peakNits, kPqMaxNits) : kDefaultPqPeakNits;
    case TransferFamily::Hlg:
      return hlgPeak;
    default:
      return kBt2408ReferenceWhiteNits;
  }
}

SourceColor ApplyColourOverride(const SourceColor& source, const ColourOverride& o) {
  SourceColor s = source;
  if (o.transfer != 0) {
    s.transfer = o.transfer;
    s.log = o.log;
  }
  if (o.primaries != 0) {
    s.primaries = o.primaries;
  }
  return s;
}

Status BuildColorStage(const SourceColor& sourceIn, const OutputColor& output,
                       const ColorOps& ops, ColorStageDesc* out) {
  *out = ColorStageDesc{};
  out->ops = ops;
  out->hlgPeakNits = output.hlgPeakNits > 0 ? output.hlgPeakNits : kHlgNominalPeakNits;
  const SourceColor source = ApplyColourOverride(sourceIn, ops.override);
  if (source.noCompatibleBase && !ops.override.any()) {
    return Invalid("Dolby Vision without a compatible base layer (profile 5) cannot be shown; "
                   "only profiles with an HDR10, HLG or SDR base (8.1, 8.4, 8.2, 9) can");
  }
  const bool appleLog = source.log == LogCurve::AppleLog;
  const TransferFamily from = appleLog ? TransferFamily::Hlg : FamilyOfTransfer(source.transfer);
  const TransferFamily to = FamilyOfTransfer(output.transfer);
  if (from == TransferFamily::Unsupported) {
    return Invalid("source transfer " + std::to_string(source.transfer) + " is not supported");
  }
  if (to == TransferFamily::Unsupported || to == TransferFamily::Linear) {
    return Invalid("output transfer " + std::to_string(output.transfer) + " is not supported");
  }
  const bool fromHdr = from == TransferFamily::Pq || from == TransferFamily::Hlg;
  const bool toHdr = to == TransferFamily::Pq || to == TransferFamily::Hlg;
  // Apple Log is BT.2020 whatever the stream's primaries say.
  const int srcPrimaries = appleLog ? h273::kPrimariesBt2020 : source.primaries;

  GamutStep main;
  Status st = MakeGamut(srcPrimaries, output.primaries, &main);
  if (!st.ok) return st;

  const auto& lut = ops.lut;
  if (lut.enabled) {
    if (lut.size3d < 2 && lut.size1d < 2) {
      return Invalid("the LUT has no entries");
    }
    if (lut.inputSpace == LutInputSpace::AppleLog && !appleLog) {
      return Invalid("lut.inputSpace 'appleLog' needs an Apple Log source (set colourOverride)");
    }
  }

  const bool sameCurveClass = from == to && !appleLog;
  if (!lut.enabled && sameCurveClass && main.mode == GamutMode::Identity) {
    // SDR on SDR (BT.709 / BT.601 / sRGB curves alike), PQ on PQ, HLG on HLG,
    // linear on linear: the encoded values pass through.
    return Status::Ok();
  }
  out->identity = false;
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
      out->decode = appleLog ? Curve::AppleLog : Curve::Hlg;
      break;
  }
  switch (to) {
    case TransferFamily::Sdr:
      // SDR on SDR with another gamut: the same curve on both sides, so only
      // the gamut changes (no BT.1886 / sRGB tone shift).
      out->encode = from == TransferFamily::Sdr ? out->decode : Curve::Bt1886;
      break;
    case TransferFamily::Pq:
      out->encode = Curve::Pq;
      break;
    case TransferFamily::Hlg:
    default:
      out->encode = Curve::Hlg;
      break;
  }

  // Tone mapping: where the source reaches above what the output holds.
  const double srcPeak = SourcePeakNits(source, output);
  const double outPeak = to == TransferFamily::Sdr   ? kBt2408ReferenceWhiteNits
                         : to == TransferFamily::Hlg ? out->hlgPeakNits
                                                     : kPqMaxNits;
  out->eetf.sourcePeakNits = srcPeak;
  out->eetf.targetPeakNits = outPeak;
  out->toneMap = fromHdr && srcPeak > outPeak;
  out->gamut = main;

  if (!lut.enabled) {
    return Status::Ok();
  }
  out->lutMode = lut.inputSpace == LutInputSpace::Rec709  ? LutMode::Rec709
                 : lut.inputSpace == LutInputSpace::Linear ? LutMode::Linear
                                                           : LutMode::Signal;
  st = MakeGamut(srcPrimaries, h273::kPrimariesBt709, &out->toSdr709);
  if (!st.ok) return st;
  // After the LUT the light is BT.709: the main gamut step starts there.
  st = MakeGamut(h273::kPrimariesBt709, output.primaries, &out->gamut);
  if (!st.ok) return st;
  if (out->lutMode == LutMode::Linear) {
    // Linear: no compression into BT.709 (the LUT sees the light as it is,
    // negative channels clipped); the tone map follows the LUT.
    if (out->toSdr709.mode == GamutMode::Compress) out->toSdr709.mode = GamutMode::Matrix;
    return Status::Ok();
  }
  // Rec.709-output LUTs: the SDR render feeds / blends, the LUT's result is SDR.
  out->sdrCurve = from == TransferFamily::Sdr ? SdrCurve(source) : Curve::Bt1886;
  out->eetf709.sourcePeakNits = srcPeak;
  out->eetf709.targetPeakNits = kBt2408ReferenceWhiteNits;
  out->toneMap709 = fromHdr && srcPeak > kBt2408ReferenceWhiteNits;
  out->liftBack = toHdr && out->toneMap709;
  // The lift-back returns the light to the source peak: where that is above
  // what the output holds (Apple Log 4000 cd/m2 on HLG 1000), the main tone
  // map follows, or the top of the range clips.
  out->toneMap = out->liftBack && srcPeak > outPeak;
  if (to == TransferFamily::Sdr) {
    out->encode = out->sdrCurve;
  }
  return Status::Ok();
}

namespace {

double Normalised(double v, double lo, double hi) { return Clamp01((v - lo) / (hi - lo)); }

Vec3 SampleLut(const ColorOps::Lut& lut, const Vec3& in) {
  Vec3 v = in;
  if (lut.size1d >= 2 && lut.data1d != nullptr) {
    const Vec3 n = {Normalised(v[0], lut.domain1dMin[0], lut.domain1dMax[0]),
                    Normalised(v[1], lut.domain1dMin[1], lut.domain1dMax[1]),
                    Normalised(v[2], lut.domain1dMin[2], lut.domain1dMax[2])};
    v = SampleLut1D({lut.size1d, lut.data1d}, n);
  }
  if (lut.size3d >= 2 && lut.data3d != nullptr) {
    const Vec3 n = {Normalised(v[0], lut.domain3dMin[0], lut.domain3dMax[0]),
                    Normalised(v[1], lut.domain3dMin[1], lut.domain3dMax[1]),
                    Normalised(v[2], lut.domain3dMin[2], lut.domain3dMax[2])};
    v = SampleLutTetrahedral({lut.size3d, lut.data3d}, n);
  }
  return v;
}

Vec3 Mix(const Vec3& a, const Vec3& b, double t) {
  return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

}  // namespace

Vec3 EvaluateColorStage(const ColorStageDesc& stage, const Vec3& rgb) {
  if (stage.identity) {
    return Clamp01(rgb);
  }
  Vec3 l = Decode(stage, rgb);
  const double w = kBt2408ReferenceWhiteNits / kPqMaxNits;
  const double strength = std::clamp(stage.ops.lut.strength, 0.0, 1.0);
  switch (stage.lutMode) {
    case LutMode::None:
      break;
    case LutMode::Linear: {
      Vec3 x = Scale(ApplyGamut(stage.toSdr709, l), 1.0 / w);
      x = Mix(x, SampleLut(stage.ops.lut, x), strength);
      l = Scale({std::max(x[0], 0.0), std::max(x[1], 0.0), std::max(x[2], 0.0)}, w);
      break;
    }
    case LutMode::Rec709:
    case LutMode::Signal: {
      const Vec3 t = stage.toneMap709 ? ToneMap(l, stage.eetf709, false) : l;
      const Vec3 s709 = ApplyGamut(stage.toSdr709, t);
      const Vec3 base = Clamp01({ApplyCurve(stage.sdrCurve, s709[0] / w, true),
                                 ApplyCurve(stage.sdrCurve, s709[1] / w, true),
                                 ApplyCurve(stage.sdrCurve, s709[2] / w, true)});
      const Vec3 in = stage.lutMode == LutMode::Rec709 ? base : rgb;
      const Vec3 o = Clamp01(Mix(base, SampleLut(stage.ops.lut, in), strength));
      l = Scale({ApplyCurve(stage.sdrCurve, o[0], false), ApplyCurve(stage.sdrCurve, o[1], false),
                 ApplyCurve(stage.sdrCurve, o[2], false)},
                w);
      if (stage.liftBack) l = ToneMap(l, stage.eetf709, true);
      break;
    }
  }
  if (stage.toneMap) {
    l = ToneMap(l, stage.eetf, false);
  }
  l = ApplyGamut(stage.gamut, l);
  return Clamp01(Encode(stage, l));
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
  // E25 detection.
  switch (track.log) {
    case StreamLogCurve::AppleLog:
      s.log = LogCurve::AppleLog;
      s.primaries = h273::kPrimariesBt2020;
      break;
    case StreamLogCurve::AppleLog2:
      s.log = LogCurve::Other;
      break;
    case StreamLogCurve::None:
    default:
      break;
  }
  // Dolby Vision is decoded as its base layer (the RPU is dropped): 8.4 is
  // HLG, 8.1 HDR10, 8.2 / 9 SDR, as the stream's own VUI says; profile 5 has
  // no such base.
  s.noCompatibleBase = track.dolbyVision.profile == 5;
  if (track.hdr.hasContentLight && track.hdr.maxCll > 0) {
    s.peakNits = track.hdr.maxCll;
  }
  if (track.hdr.hasMastering && track.hdr.maxLuminance > 0) {
    s.peakNits = s.peakNits > 0 ? std::min(s.peakNits, track.hdr.maxLuminance)
                                : track.hdr.maxLuminance;
  }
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

OutputColor OutputColorForRequest(const VideoTrackInfo& track, ColorRange pixelRange,
                                  const OutputRequest& request, bool* keptHdr) {
  const SourceColor src = SourceColorForTrack(track, pixelRange);
  const bool hdrSource = IsHdrSource(src);
  if (keptHdr) *keptHdr = false;
  if (request.range == DynamicRange::KeepHdr &&
      (hdrSource || request.format != HdrFormat::Auto)) {
    OutputColor o;
    const bool pq = request.format == HdrFormat::Pq ||
                    (request.format == HdrFormat::Auto && src.log == LogCurve::None &&
                     FamilyOfTransfer(src.transfer) == TransferFamily::Pq);
    o.primaries = h273::kPrimariesBt2020;
    o.transfer = pq ? h273::kTransferPq : h273::kTransferHlg;
    o.matrix = h273::kMatrixBt2020Ncl;
    o.range = ColorRange::Limited;
    o.bitDepth = 10;
    o.siting = ChromaSiting::Left;
    o.tag.primaries = o.primaries;
    o.tag.transfer = o.transfer;
    o.tag.matrix = o.matrix;
    o.tag.range = 1;
    if (keptHdr) *keptHdr = true;
    return o;
  }
  if (!hdrSource) {
    return OutputColorForExport(track, pixelRange, true);
  }
  OutputColor o;
  o.primaries = h273::kPrimariesBt709;
  o.transfer = h273::kTransferBt709;
  o.matrix = h273::kMatrixBt709;
  o.range = ColorRange::Limited;
  o.bitDepth = 8;
  o.siting = ChromaSiting::Left;
  o.tag.primaries = o.primaries;
  o.tag.transfer = o.transfer;
  o.tag.matrix = o.matrix;
  o.tag.range = 1;
  return o;
}

HdrStaticInfo OutputHdrMetadata(const VideoTrackInfo& main, const OutputColor& output) {
  HdrStaticInfo h;
  if (output.transfer != h273::kTransferPq) return h;
  const SourceColor src = SourceColorForTrack(main, main.range);
  const bool pqSource = src.log == LogCurve::None && FamilyOfTransfer(src.transfer) == TransferFamily::Pq;
  if (pqSource && main.hdr.hasMastering) {
    h = main.hdr;
    if (!h.hasContentLight) h.maxCll = h.maxFall = 0;
    return h;
  }
  Chromaticities c;
  PrimariesChromaticities(h273::kPrimariesBt2020, &c);
  const double prim[8] = {c.rx, c.ry, c.gx, c.gy, c.bx, c.by, c.wx, c.wy};
  for (int i = 0; i < 8; ++i) h.primaries[i] = prim[i];
  h.hasMastering = true;
  h.maxLuminance = std::min(SourcePeakNits(src, output), kPqMaxNits);
  if (!IsHdrSource(src)) h.maxLuminance = kBt2408ReferenceWhiteNits;
  h.minLuminance = 0.0001;
  if (pqSource && main.hdr.hasContentLight) {
    h.hasContentLight = true;
    h.maxCll = main.hdr.maxCll;
    h.maxFall = main.hdr.maxFall;
  }
  return h;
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
