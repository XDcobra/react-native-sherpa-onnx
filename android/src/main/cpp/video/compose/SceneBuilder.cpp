#include "compose/SceneBuilder.h"

#include "compose/ColorString.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

void EvenDim(int* v) {
  if (*v < 2) {
    *v = 2;
  }
  *v &= ~1;
}

int NormalizedRotation(int degrees) {
  const int d = degrees % 360;
  return d < 0 ? d + 360 : d;
}

constexpr int kMaxCanvasSide = 16384;
/** The largest canvas blur, as a fraction of the canvas's shorter side. */
constexpr double kMaxBlurFraction = 0.25;
constexpr double kMaxCropZoom = 32.0;

bool ValidFraction(double v) { return std::isfinite(v) && v >= 0.0 && v <= 1.0; }

Status Invalid(const std::string& message) {
  return Status::Fail(kErrInvalidArgument, message);
}

/** E25 colour operations of a segment or layer: a LUT has entries and a strength 0..1. */
Status ValidateColourOps(const ColorOps& ops, const std::string& at) {
  if (!ops.lut.enabled) return Status::Ok();
  if (!ValidFraction(ops.lut.strength)) return Invalid(at + "lut strength must be 0..1");
  if (ops.lut.size3d < 2 && ops.lut.size1d < 2) return Invalid(at + "the LUT has no entries");
  if ((ops.lut.size3d >= 2 && ops.lut.texture3d == 0) ||
      (ops.lut.size1d >= 2 && ops.lut.texture1d == 0)) {
    return Invalid(at + "the LUT is not uploaded");
  }
  return Status::Ok();
}

/** Frames of a snapped blank: those whose grid time lies before its end. */
int64_t SnappedBlankFrames(int64_t blankUs, int fps) {
  int64_t k = std::max<int64_t>(
      1, static_cast<int64_t>(std::ceil(static_cast<double>(blankUs) * fps / 1e6)));
  while (k > 1 && FrameGridUs(k - 1, fps) >= blankUs) {
    --k;
  }
  while (FrameGridUs(k, fps) < blankUs) {
    ++k;
  }
  return k;
}

}  // namespace

// --- Plan timing ----------------------------------------------------------------

int ExportFps(const Timeline* tl, Rational nominalFps) {
  if (nominalFps.num > 0 && nominalFps.den > 0) {
    const int fps = (nominalFps.num + nominalFps.den / 2) / nominalFps.den;
    return std::max(1, fps);
  }
  if (tl && tl->frameCount() > 1) {
    const int64_t dur = tl->endUs() - tl->startUs();
    if (dur > 0) {
      return std::max(1, static_cast<int>((tl->frameCount() * 1000000LL) / dur));
    }
  }
  return 30;
}

void UprightSize(int displayWidth, int displayHeight, int codedWidth, int codedHeight,
                 int rotationDegrees, int* w, int* h) {
  int dw = displayWidth;
  int dh = displayHeight;
  if (dw <= 0 || dh <= 0) {
    dw = codedWidth;
    dh = codedHeight;
    const int rot = NormalizedRotation(rotationDegrees);
    if (rot == 90 || rot == 270) {
      std::swap(dw, dh);
    }
  }
  *w = dw;
  *h = dh;
}

namespace {

/** `maxSide` scaling (truncating, never up), each side at least 2 and even. */
void ScaleToMaxSide(int dw, int dh, int maxSide, int* w, int* h) {
  if (maxSide > 0) {
    const int longest = std::max(dw, dh);
    if (longest > maxSide && longest > 0) {
      dw = std::max(2, static_cast<int>(static_cast<int64_t>(dw) * maxSide / longest));
      dh = std::max(2, static_cast<int>(static_cast<int64_t>(dh) * maxSide / longest));
    }
  }
  EvenDim(&dw);
  EvenDim(&dh);
  *w = dw;
  *h = dh;
}

}  // namespace

void ExportOutputSize(int displayWidth, int displayHeight, int codedWidth, int codedHeight,
                      int rotationDegrees, int maxSide, int* w, int* h) {
  CanvasOutputSize({}, displayWidth, displayHeight, codedWidth, codedHeight, rotationDegrees,
                   maxSide, w, h);
}

void CanvasOutputSize(const CanvasSpec& canvas, int displayWidth, int displayHeight,
                      int codedWidth, int codedHeight, int rotationDegrees, int maxSide,
                      int* w, int* h) {
  int bw = canvas.width;
  int bh = canvas.height;
  if (bw <= 0 || bh <= 0) {
    UprightSize(displayWidth, displayHeight, codedWidth, codedHeight, rotationDegrees, &bw, &bh);
  }
  ScaleToMaxSide(bw, bh, maxSide, w, h);
}

Status ValidateCanvas(const CanvasSpec& cv) {
  if ((cv.width > 0) != (cv.height > 0) || cv.width < 0 || cv.height < 0 ||
      cv.width > kMaxCanvasSide || cv.height > kMaxCanvasSide) {
    return Invalid("composition: canvas needs both sides, 1.." + std::to_string(kMaxCanvasSide));
  }
  // The wire carries the public fraction already multiplied by the shorter side.
  const double shortSide = static_cast<double>(std::min(cv.width, cv.height));
  const double limit = kMaxBlurFraction * shortSide * (1.0 + 1e-9);
  if (!std::isfinite(cv.blurRadius) || cv.blurRadius < 0 || cv.blurRadius > limit) {
    return Invalid(
        "composition: canvas.background.blur.radius must be 0..0.25 of the canvas's shorter side");
  }
  return Status::Ok();
}

Status ParseFraming(const FramingWire& framing, size_t pieces, FramingSpec* out) {
  *out = FramingSpec{};
  const std::vector<double>& wire = framing.numbers;
  if (wire.empty()) {
    return Status::Ok();
  }
  constexpr size_t kHeader = 4;
  constexpr size_t kPiece = 5;
  if (wire.size() != kHeader + kPiece * pieces) {
    return Invalid("framing: " + std::to_string(wire.size()) + " numbers for " +
                   std::to_string(pieces) + " pieces");
  }
  for (double v : wire) {
    if (!std::isfinite(v)) {
      return Invalid("framing: numbers must be finite");
    }
  }
  auto side = [](double v) { return static_cast<int>(std::lround(v)); };
  out->canvas.width = side(wire[0]);
  out->canvas.height = side(wire[1]);
  const int background = side(wire[2]);
  out->canvas.background = background == 1 ? BackgroundKind::Blur : BackgroundKind::Color;
  out->canvas.blurRadius = wire[3];
  if (background == 2) {
    // The caller's `canvas.background.color` string, read by the one parser.
    Rgba rgba;
    std::string error;
    if (!ParseOpaqueColorString(framing.canvasColor, "canvas.background.color", &rgba, &error)) {
      return Invalid(error);
    }
    out->canvas.color = {rgba.r, rgba.g, rgba.b};
  }
  out->looks.resize(pieces);
  for (size_t i = 0; i < pieces; ++i) {
    const double* p = wire.data() + kHeader + kPiece * i;
    PieceLook& look = out->looks[i];
    const int fit = side(p[0]);
    look.fit = fit == 2 ? Fit::Contain : fit == 1 ? Fit::Fill : Fit::Stretch;
    if (p[4] >= 0.5) {
      look.crop = CropSpec{p[1], p[2], p[3]};
    }
  }
  return Status::Ok();
}

// --- Framing (E23) -----------------------------------------------------------------

Framing ComputeFraming(Fit fit, const std::optional<CropSpec>& crop, double pw, double ph,
                       int cw, int ch) {
  Framing f;
  const double canvasW = cw;
  const double canvasH = ch;
  const double zoom = crop ? crop->zoom : 1.0;
  double ww = pw;
  double wh = ph;
  if (fit == Fit::Fill) {
    // The largest window of the canvas aspect inside the picture.
    const double cover = std::max(canvasW / pw, canvasH / ph);
    ww = canvasW / cover;
    wh = canvasH / cover;
  }
  ww /= zoom;
  wh /= zoom;
  const double cx = crop ? crop->x * pw : pw / 2.0;
  const double cy = crop ? crop->y * ph : ph / 2.0;
  f.window.w = ww;
  f.window.h = wh;
  f.window.x = std::clamp(cx - ww / 2.0, 0.0, std::max(0.0, pw - ww));
  f.window.y = std::clamp(cy - wh / 2.0, 0.0, std::max(0.0, ph - wh));
  if (fit == Fit::Contain) {
    // The picture's aspect, fitted inside the canvas, on whole pixels, centred.
    const double s = std::min(canvasW / pw, canvasH / ph);
    double dw = std::min(canvasW, std::max(1.0, std::round(pw * s)));
    double dh = std::min(canvasH, std::max(1.0, std::round(ph * s)));
    // A side that is the canvas's to within a pixel is the canvas's.
    if (std::abs(pw * s - canvasW) < 1.0) dw = canvasW;
    if (std::abs(ph * s - canvasH) < 1.0) dh = canvasH;
    f.dest = {std::round((canvasW - dw) / 2.0), std::round((canvasH - dh) / 2.0), dw, dh};
  } else {
    f.dest = {0, 0, canvasW, canvasH};
  }
  f.coversCanvas = f.dest.x <= 0 && f.dest.y <= 0 && f.dest.w >= canvasW && f.dest.h >= canvasH;
  return f;
}

RectD UprightToCoded(const RectD& window, double uprightWidth, double uprightHeight,
                     int rotationDegrees, bool mirrorHorizontal, double codedWidth,
                     double codedHeight) {
  (void)uprightHeight;
  RectD w = window;
  if (mirrorHorizontal) {
    w.x = uprightWidth - (w.x + w.w);
  }
  switch (NormalizedRotation(rotationDegrees)) {
    case 90:
      return {w.y, codedHeight - (w.x + w.w), w.h, w.w};
    case 180:
      return {codedWidth - (w.x + w.w), codedHeight - (w.y + w.h), w.w, w.h};
    case 270:
      return {codedWidth - (w.y + w.h), w.x, w.h, w.w};
    default:
      return w;
  }
}

int64_t FrameGridUs(int64_t frame, int fps) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(frame) * 1000000.0 / fps));
}

int64_t BlankFrameCount(int64_t blankUs, int fps) {
  // Frame k belongs to the blank when (k + 1/2) / fps < blankUs:
  // (2k + 1) * 1e6 < 2 * blankUs * fps.
  const int64_t num = 2 * blankUs * fps - 1000000;
  const int64_t count = num <= 0 ? 0 : (num + 1999999) / 2000000;
  return std::max<int64_t>(1, count);
}

void PieceFrameRange(const Timeline& tl, int64_t fromUs, int64_t toUs,
                     int64_t* first, int64_t* past) {
  const int64_t n = tl.frameCount();
  int64_t f = tl.FirstSampleAtOrAfterMid(fromUs);
  int64_t p = tl.FirstSampleAtOrAfterMid(toUs);
  if (p - 1 < f || f >= n) {
    // No midpoint in the range (shorter than a frame): the covering frame.
    f = tl.SampleAtPts(fromUs);
    p = f + 1;
  }
  *first = f;
  *past = p;
}

void SnapPlanToFrames(const Timeline* tl, int fps, ExportPlan* plan) {
  SnapPlanToFrames(std::vector<const Timeline*>{tl}, fps, plan);
}

void SnapPlanToFrames(const std::vector<const Timeline*>& timelines, int fps, ExportPlan* plan) {
  int64_t cursor = 0;
  for (ExportPiece& p : plan->pieces) {
    p.outStartUs = cursor;
    const Timeline* tl = p.source >= 0 && static_cast<size_t>(p.source) < timelines.size()
                             ? timelines[static_cast<size_t>(p.source)]
                             : nullptr;
    if (p.blank) {
      p.blankUs = FrameGridUs(BlankFrameCount(p.blankUs, fps), fps);
    } else if (tl != nullptr && !tl->empty()) {
      int64_t first = 0;
      int64_t past = 0;
      PieceFrameRange(*tl, p.srcFromUs, p.srcToUs, &first, &past);
      SampleEntry a;
      SampleEntry b;
      if (past > first && tl->Get(first, &a).ok) {
        p.srcFromUs = a.ptsUs;
        p.srcToUs = tl->Get(past, &b).ok ? b.ptsUs : tl->endUs();
      }
    }
    cursor += p.durationUs();
  }
  plan->durationUs = cursor;
}

// --- Composition -------------------------------------------------------------------

namespace {

constexpr double kMaxLayerWidth = 4.0;

bool Finite(double v) { return std::isfinite(v); }

/** The crop window of a layer in upright source pixels (a circle: the centred square of it). */
RectD LayerWindow(const LayerInput& l, double uw, double uh) {
  RectD c = l.crop.value_or(RectD{0, 0, 1, 1});
  RectD w{c.x * uw, c.y * uh, c.w * uw, c.h * uh};
  if (l.shape == LayerShape::Circle && std::abs(w.w - w.h) > 1e-9) {
    const double side = std::min(w.w, w.h);
    w.x += (w.w - side) / 2.0;
    w.y += (w.h - side) / 2.0;
    w.w = side;
    w.h = side;
  }
  return w;
}

Status ValidateLayer(const LayerInput& l, size_t i, size_t sources) {
  const std::string at = "layer " + std::to_string(i) + ": ";
  if (l.sourceIndex < 1 || static_cast<size_t>(l.sourceIndex) > sources) {
    return Invalid(at + "source " + std::to_string(l.sourceIndex) + " does not exist");
  }
  if (l.toUs <= l.fromUs || l.fromUs < 0) return Invalid(at + "needs 0 <= fromUs < toUs");
  if (l.sourceInUs < 0) return Invalid(at + "sourceInUs must be >= 0");
  if (!Finite(l.cx) || !Finite(l.cy) || !Finite(l.rotationDeg)) {
    return Invalid(at + "box cx, cy and rotation must be finite");
  }
  if (!Finite(l.w) || l.w <= 0 || l.w > kMaxLayerWidth) {
    return Invalid(at + "box w must be > 0 and <= 4 (fractions of the frame width)");
  }
  if (l.crop) {
    const RectD& c = *l.crop;
    if (!ValidFraction(c.x) || !ValidFraction(c.y) || !ValidFraction(c.w) || !ValidFraction(c.h) ||
        c.w <= 0 || c.h <= 0 || c.x + c.w > 1.0 + 1e-9 || c.y + c.h > 1.0 + 1e-9) {
      return Invalid(at + "sourceRect x, y, w, h must be fractions of the source inside it");
    }
  }
  if (!Finite(l.cornerRadius) || l.cornerRadius < 0 || l.cornerRadius > 0.5) {
    return Invalid(at + "cornerRadius must be 0..0.5 (of the box's shorter side)");
  }
  if (!Finite(l.borderWidth) || l.borderWidth < 0 || l.borderWidth > 0.5) {
    return Invalid(at + "border width must be 0..0.5 (of the frame's shorter side)");
  }
  for (double v : {l.borderColor.r, l.borderColor.g, l.borderColor.b, l.borderColor.a}) {
    if (!ValidFraction(v)) return Invalid(at + "border color channels must be 0..1");
  }
  if (!ValidFraction(l.opacity)) return Invalid(at + "opacity must be 0..1");
  if (auto cs = ValidateColourOps(l.colour, at); !cs.ok) return cs;
  return Status::Ok();
}

}  // namespace

Result<Composition> Composition::Prepare(CompositionInput input) {
  Result<Composition> r;
  auto fail = [&](Status st) {
    r.status = std::move(st);
    return r;
  };
  if (input.plan.pieces.empty()) {
    return fail(Invalid("composition: empty plan"));
  }
  if (input.main.image.has_value()) {
    return fail(Invalid("composition: the export's own clip must be a video"));
  }
  if (!input.texts.empty() && input.textRasterizer == nullptr) {
    return fail(Invalid("composition: texts need a text rasteriser"));
  }
  for (size_t i = 0; i < input.texts.size(); ++i) {
    const text::TextSpec& t = input.texts[i];
    if (t.toUs <= t.fromUs || t.fromUs < 0) {
      return fail(Invalid("text " + std::to_string(i) + ": needs 0 <= fromUs < toUs"));
    }
    if (t.text16.empty()) {
      return fail(Invalid("text " + std::to_string(i) + ": the text is empty"));
    }
  }
  {
    Status st = ValidateCanvas(input.canvas);
    if (!st.ok) {
      return fail(std::move(st));
    }
  }
  if (!input.looks.empty() && input.looks.size() != input.plan.pieces.size()) {
    return fail(Invalid("composition: looks must have one entry per piece"));
  }
  for (const PieceLook& look : input.looks) {
    if (look.crop.has_value()) {
      const CropSpec& c = *look.crop;
      if (!ValidFraction(c.x) || !ValidFraction(c.y) || !std::isfinite(c.zoom) || c.zoom < 1.0 ||
          c.zoom > kMaxCropZoom) {
        return fail(Invalid("composition: crop x, y must be 0..1 and zoom 1.." +
                            std::to_string(static_cast<int>(kMaxCropZoom))));
      }
    }
    if (auto cs = ValidateColourOps(look.colour, "composition: segments: "); !cs.ok) {
      return fail(cs);
    }
  }
  const VideoSourceInfo& main = input.main;
  if (main.width <= 0 || main.height <= 0) {
    return fail(Invalid("composition: main source size"));
  }
  // E24: every source and what names it.
  for (size_t k = 0; k < input.sources.size(); ++k) {
    const VideoSourceInfo& src = input.sources[k];
    const std::string at = "source " + std::to_string(k + 1) + ": ";
    if (src.width <= 0 || src.height <= 0) return fail(Invalid(at + "size"));
    if (src.image.has_value()) {
      if (src.image->texture == 0 || src.image->kind != DrawKind::Image) {
        return fail(Invalid(at + "an image source needs its texture"));
      }
    } else if (src.timeline == nullptr || src.timeline->empty()) {
      return fail(Invalid(at + "the video has no timeline"));
    }
  }
  for (size_t i = 0; i < input.plan.pieces.size(); ++i) {
    const ExportPiece& p = input.plan.pieces[i];
    if (p.source < 0 || static_cast<size_t>(p.source) > input.sources.size()) {
      return fail(Invalid("segment " + std::to_string(i) + ": source " + std::to_string(p.source) +
                          " does not exist"));
    }
    const bool image = p.source > 0 && input.sources[p.source - 1].image.has_value();
    if (p.blank && p.source > 0 && !image) {
      return fail(Invalid("segment " + std::to_string(i) + ": a video source needs fromUs / toUs"));
    }
    if (!p.blank && image) {
      return fail(Invalid("segment " + std::to_string(i) + ": an image source needs durationUs"));
    }
  }
  for (size_t i = 0; i < input.layers.size(); ++i) {
    Status st = ValidateLayer(input.layers[i], i, input.sources.size());
    if (!st.ok) return fail(st);
  }
  if (input.plan.hasSource() && (main.timeline == nullptr || main.timeline->empty())) {
    return fail(Invalid("composition: the main source has no timeline"));
  }
  for (size_t i = 0; i < input.overlays.size(); ++i) {
    const ExportOverlaySpec& s = input.overlays[i].spec;
    const std::string at = "overlay " + std::to_string(i) + ": ";
    if (s.toUs <= s.fromUs || s.fromUs < 0) {
      return fail(Invalid(at + "needs 0 <= fromUs < toUs"));
    }
    if (!ValidFraction(s.x) || !ValidFraction(s.y) || !ValidFraction(s.w) ||
        !ValidFraction(s.h) || s.w <= 0.0 || s.h <= 0.0) {
      return fail(Invalid(at + "x, y, w, h must be fractions of the frame"));
    }
    if (!ValidFraction(s.opacity)) {
      return fail(Invalid(at + "opacity must be 0..1"));
    }
    if (input.overlays[i].image.width <= 0 || input.overlays[i].image.height <= 0) {
      return fail(Invalid(at + "image size"));
    }
  }

  Composition c;
  c.input_ = std::move(input);
  CompositionInput& in = c.input_;
  const VideoSourceInfo& m = in.main;
  c.fps_ = in.fps > 0 ? in.fps : ExportFps(m.timeline, m.nominalFps);
  CanvasOutputSize(in.canvas, m.displayWidth, m.displayHeight, m.width, m.height,
                   m.transform.rotationDegrees, in.maxSide, &c.width_, &c.height_);
  const int sourceCount = c.sourceCount();
  c.upright_.resize(static_cast<size_t>(sourceCount));
  for (int k = 0; k < sourceCount; ++k) {
    const VideoSourceInfo& src = c.source(k);
    UprightSize(src.displayWidth, src.displayHeight, src.width, src.height,
                src.image ? 0 : src.transform.rotationDegrees, &c.upright_[k][0],
                &c.upright_[k][1]);
  }
  {
    // The blur's sigma follows the output size (a thumbnail looks like the export).
    int bw = 0;
    int bh = 0;
    CanvasOutputSize(in.canvas, m.displayWidth, m.displayHeight, m.width, m.height,
                     m.transform.rotationDegrees, 0, &bw, &bh);
    c.blurSigma_ = in.canvas.blurRadius *
                   (static_cast<double>(c.width_) / bw + static_cast<double>(c.height_) / bh) / 2.0;
  }
  std::vector<const Timeline*> timelines;
  for (int k = 0; k < sourceCount; ++k) timelines.push_back(c.TimelineOf(k));
  SnapPlanToFrames(timelines, c.fps_, &in.plan);

  int64_t total = 0;
  c.pieces_.reserve(in.plan.pieces.size());
  for (const ExportPiece& p : in.plan.pieces) {
    PieceFrames pf;
    pf.firstOutFrame = total;
    if (p.blank) {
      pf.count = SnappedBlankFrames(p.blankUs, c.fps_);
    } else {
      int64_t first = 0;
      int64_t past = 0;
      PieceFrameRange(*c.TimelineOf(p.source), p.srcFromUs, p.srcToUs, &first, &past);
      pf.firstSource = first;
      pf.count = past - first;
    }
    total += pf.count;
    c.pieces_.push_back(pf);
  }
  c.frameCount_ = total;

  // E23: where the picture goes on the canvas, per piece (with its source's size).
  c.geometry_.resize(in.plan.pieces.size());
  for (size_t i = 0; i < in.plan.pieces.size(); ++i) {
    const ExportPiece& p = in.plan.pieces[i];
    if (p.blank && !p.still()) {
      continue;
    }
    const VideoSourceInfo& src = c.source(p.source);
    const double uw = c.upright_[p.source][0];
    const double uh = c.upright_[p.source][1];
    const bool framed = !in.looks.empty() &&
                        (in.looks[i].fit != Fit::Stretch || in.looks[i].crop.has_value());
    PieceGeometry& g = c.geometry_[i];
    if (!framed && in.canvas.width == 0 && p.source == 0) {
      // Today's export: the whole picture on the whole canvas, exactly.
      g.framing = ComputeFraming(Fit::Stretch, std::nullopt, uw, uh, c.width_, c.height_);
    } else {
      // A canvas, a crop or another source without a fit fills (covers) the canvas.
      const Fit fit = in.looks.empty() || in.looks[i].fit == Fit::Stretch ? Fit::Fill
                                                                          : in.looks[i].fit;
      const std::optional<CropSpec> crop = in.looks.empty() ? std::nullopt : in.looks[i].crop;
      g.framing = ComputeFraming(fit, crop, uw, uh, c.width_, c.height_);
    }
    const int rot = src.image ? 0 : src.transform.rotationDegrees;
    const bool mirror = src.image ? false : src.transform.mirrorHorizontal;
    g.codedWindow = UprightToCoded(g.framing.window, uw, uh, rot, mirror, src.width, src.height);
  }

  // Colour (E25): one stage per piece, from its source's description and the
  // piece's look (override, LUT).
  c.pieceStages_.resize(in.plan.pieces.size());
  for (size_t i = 0; i < in.plan.pieces.size(); ++i) {
    const ExportPiece& p = in.plan.pieces[i];
    if (p.blank && !p.still()) continue;
    const VideoSourceInfo& src = c.source(p.source);
    const SourceColor color = src.image ? src.image->color : src.color;
    auto st = BuildColorStage(color, in.output, in.looks.empty() ? ColorOps{} : in.looks[i].colour,
                              &c.pieceStages_[i]);
    if (!st.ok) {
      return fail(Status::Fail(st.errorCode.c_str(),
                               "segments[" + std::to_string(i) + "]: " + st.errorMessage));
    }
  }

  // E24: the layers' boxes in canvas pixels.
  const double shortSide = std::min(c.width_, c.height_);
  c.layerGeometry_.resize(in.layers.size());
  c.layerStages_.resize(in.layers.size());
  for (size_t i = 0; i < in.layers.size(); ++i) {
    const LayerInput& l = in.layers[i];
    const VideoSourceInfo& src = c.source(l.sourceIndex);
    const double uw = c.upright_[l.sourceIndex][0];
    const double uh = c.upright_[l.sourceIndex][1];
    const RectD window = LayerWindow(l, uw, uh);
    const int rot = src.image ? 0 : NormalizedRotation(src.transform.rotationDegrees);
    const bool mirror = src.image ? false : src.transform.mirrorHorizontal;
    LayerGeometry& g = c.layerGeometry_[i];
    g.codedWindow = UprightToCoded(window, uw, uh, rot, mirror, src.width, src.height);
    // The box on the canvas (upright): width from the frame, height from the crop's aspect.
    double bw = l.w * c.width_;
    double bh = bw * window.h / window.w;
    double cx = l.cx * c.width_;
    double cy = l.cy * c.height_;
    const double turn = std::fmod(std::fmod(l.rotationDeg, 360.0) + 360.0, 360.0);
    if (l.shape == LayerShape::Rect && turn == 0.0) {
      // Whole-pixel edges: tiles of a grid meet without a seam or an overlap.
      // Half pixels round up, also a hair below one (a derived height's float error).
      auto snap = [](double v) { return std::floor(v + 0.5 + 1e-6); };
      const double x0 = snap(cx - bw / 2.0);
      const double x1 = snap(cx + bw / 2.0);
      const double y0 = snap(cy - bh / 2.0);
      const double y1 = snap(cy + bh / 2.0);
      cx = (x0 + x1) / 2.0;
      cy = (y0 + y1) / 2.0;
      bw = std::max(1.0, x1 - x0);
      bh = std::max(1.0, y1 - y0);
    }
    const bool quarter = rot == 90 || rot == 270;
    g.dst.cx = cx;
    g.dst.cy = cy;
    // The box is in the source's coded orientation; rotated it is upright.
    g.dst.width = quarter ? bh : bw;
    g.dst.height = quarter ? bw : bh;
    g.dst.mirror = mirror;
    g.dst.rotationDeg = (mirror ? (360 - rot) % 360 : rot) + l.rotationDeg;
    g.mask.feather = 1.0;
    switch (l.shape) {
      case LayerShape::Rect:
        g.mask.shape = MaskShape::Rect;
        break;
      case LayerShape::Round:
        g.mask.shape = MaskShape::Rounded;
        g.mask.cornerRadius = l.cornerRadius * std::min(bw, bh);
        break;
      case LayerShape::Circle:
        g.mask.shape = MaskShape::Circle;
        break;
    }
    if (l.borderWidth > 0 && l.borderColor.a > 0) {
      Vec3 enc;
      auto st = EncodeGraphicsColor({l.borderColor.r, l.borderColor.g, l.borderColor.b}, in.output,
                                    &enc);
      if (!st.ok) return fail(st);
      g.border.width = l.borderWidth * shortSide;
      g.border.color = {enc[0], enc[1], enc[2], l.borderColor.a};
    }
    {
      const SourceColor color = src.image ? src.image->color : src.color;
      auto st = BuildColorStage(color, in.output, l.colour, &c.layerStages_[i]);
      if (!st.ok) {
        return fail(Status::Fail(st.errorCode.c_str(),
                                 "layers[" + std::to_string(i) + "]: " + st.errorMessage));
      }
    }
  }

  // Where every source is shown; one video source never twice in one frame.
  c.spans_.assign(static_cast<size_t>(sourceCount), {});
  for (size_t i = 0; i < in.plan.pieces.size(); ++i) {
    const ExportPiece& p = in.plan.pieces[i];
    if (p.blank && !p.still()) continue;
    c.spans_[static_cast<size_t>(p.source)].push_back(
        {c.pieces_[i].firstOutFrame, c.pieces_[i].firstOutFrame + c.pieces_[i].count});
  }
  for (size_t i = 0; i < in.layers.size(); ++i) {
    const LayerInput& l = in.layers[i];
    // A layer of opacity 0 shows nothing (no frames are bound for it): its
    // source needs no decoder, and may share the time of another use.
    if (l.opacity <= 0) continue;
    // The output frames whose time lies in [from, to).
    int64_t first = -1;
    int64_t past = -1;
    c.FrameSpanOf(l.fromUs, l.toUs, &first, &past);
    if (past > first) c.spans_[static_cast<size_t>(l.sourceIndex)].push_back({first, past});
  }
  for (int k = 1; k < sourceCount; ++k) {
    if (c.source(k).image) continue;
    auto spans = c.spans_[static_cast<size_t>(k)];
    std::sort(spans.begin(), spans.end());
    for (size_t j = 1; j < spans.size(); ++j) {
      if (spans[j][0] < spans[j - 1][1]) {
        return fail(Invalid("source " + std::to_string(k) +
                            " is shown twice at once (output frame " + std::to_string(spans[j][0]) +
                            "): give each use a source of its own"));
      }
    }
  }

  c.overlayStages_.resize(in.overlays.size());
  for (size_t i = 0; i < in.overlays.size(); ++i) {
    auto st = BuildColorStage(in.overlays[i].image.color, in.output, {}, &c.overlayStages_[i]);
    if (!st.ok) {
      return fail(st);
    }
  }
  {
    // Text is SDR graphics: sRGB, and on HDR output at graphics white (203 nits).
    auto tst = BuildColorStage(ImageSourceColor(), in.output, {}, &c.textStage_);
    if (!tst.ok) {
      return fail(tst);
    }
    auto runs = std::make_shared<text::TextRunList>();
    tst = text::PrepareTextRuns(in.texts, c.width_, c.height_, in.textRasterizer, runs.get());
    if (!tst.ok) {
      return fail(tst);
    }
    c.textRuns_ = std::move(runs);
  }
  Vec3 bg;
  auto st = EncodeGraphicsColor(in.canvas.color, in.output, &bg);
  if (!st.ok) {
    return fail(st);
  }
  c.background_ = {bg[0], bg[1], bg[2], 1.0};
  r.value = std::move(c);
  return r;
}

const VideoSourceInfo& Composition::source(int k) const {
  return k <= 0 ? input_.main : input_.sources[static_cast<size_t>(k - 1)];
}

const Timeline* Composition::TimelineOf(int k) const {
  if (k < 0 || k >= sourceCount()) return nullptr;
  const VideoSourceInfo& s = source(k);
  return s.image ? nullptr : s.timeline;
}

void Composition::FrameSpanOf(int64_t fromUs, int64_t toUs, int64_t* first, int64_t* past) const {
  *first = 0;
  *past = 0;
  if (frameCount_ <= 0 || fromUs >= toUs) return;
  // Output frame times rise with the index: binary searches over FrameAt.
  auto firstAtOrAfter = [&](int64_t t) {
    int64_t lo = 0;
    int64_t hi = frameCount_;
    while (lo < hi) {
      const int64_t mid = lo + (hi - lo) / 2;
      OutputFrame f;
      if (FrameAt(mid, &f).ok && f.outPtsUs < t) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    return lo;
  };
  *first = firstAtOrAfter(fromUs);
  *past = std::max(*first, firstAtOrAfter(toUs));
}

bool Composition::UsesVideo(int k) const {
  if (k < 0 || k >= sourceCount() || source(k).image) return false;
  return !spans_[static_cast<size_t>(k)].empty();
}

void Composition::SourceSpan(int k, int64_t* first, int64_t* past) const {
  *first = 0;
  *past = 0;
  if (k < 0 || k >= sourceCount()) return;
  bool any = false;
  for (const auto& s : spans_[static_cast<size_t>(k)]) {
    if (!any) {
      *first = s[0];
      *past = s[1];
      any = true;
    } else {
      *first = std::min(*first, s[0]);
      *past = std::max(*past, s[1]);
    }
  }
}

int Composition::PeakVideoSources(int64_t leadFrames) const {
  std::vector<std::pair<int64_t, int>> events;
  for (int k = 0; k < sourceCount(); ++k) {
    if (!UsesVideo(k)) continue;
    int64_t first = 0;
    int64_t past = 0;
    SourceSpan(k, &first, &past);
    events.push_back({std::max<int64_t>(0, first - leadFrames), +1});
    events.push_back({past, -1});
  }
  // Ends before starts at the same frame: a source that ends frees its decoder.
  std::sort(events.begin(), events.end());
  int now = 0;
  int peak = 0;
  for (const auto& e : events) {
    now += e.second;
    peak = std::max(peak, now);
  }
  return peak;
}

Status Composition::FrameInPiece(size_t piece, int64_t k, OutputFrame* out) const {
  const ExportPiece& p = input_.plan.pieces[piece];
  const PieceFrames& pf = pieces_[piece];
  OutputFrame f;
  f.index = pf.firstOutFrame + k;
  f.piece = static_cast<int>(piece);
  f.blank = p.blank;
  f.source = p.source;
  if (p.blank) {
    f.outPtsUs = p.outStartUs + FrameGridUs(k, fps_);
  } else {
    f.sourceFrame = pf.firstSource + k;
    SampleEntry s;
    auto st = TimelineOf(p.source)->Get(f.sourceFrame, &s);
    if (!st.ok) {
      return st;
    }
    f.sourcePtsUs = s.ptsUs;
    f.outPtsUs = p.outStartUs + (s.ptsUs - p.srcFromUs);
  }
  *out = f;
  return Status::Ok();
}

Status Composition::FrameAt(int64_t index, OutputFrame* out) const {
  if (index < 0 || index >= frameCount_) {
    return Status::Fail(kErrFrameOutOfRange,
                        "output frame " + std::to_string(index) + " of " +
                            std::to_string(frameCount_));
  }
  auto it = std::upper_bound(
      pieces_.begin(), pieces_.end(), index,
      [](int64_t i, const PieceFrames& pf) { return i < pf.firstOutFrame; });
  const size_t piece = static_cast<size_t>(std::distance(pieces_.begin(), it)) - 1;
  return FrameInPiece(piece, index - pieces_[piece].firstOutFrame, out);
}

Status Composition::FrameNear(int64_t tUs, OutputFrame* out) const {
  if (frameCount_ <= 0) {
    return Status::Fail(kErrFrameOutOfRange, "empty composition");
  }
  if (tUs <= 0) {
    return FrameAt(0, out);
  }
  if (tUs >= input_.plan.durationUs) {
    return FrameAt(frameCount_ - 1, out);
  }
  const auto& pieces = input_.plan.pieces;
  auto it = std::upper_bound(
      pieces.begin(), pieces.end(), tUs,
      [](int64_t t, const ExportPiece& p) { return t < p.outStartUs; });
  const size_t piece = static_cast<size_t>(std::distance(pieces.begin(), it)) - 1;
  const ExportPiece& p = pieces[piece];
  const PieceFrames& pf = pieces_[piece];
  const int64_t local = tUs - p.outStartUs;
  int64_t k = 0;
  if (p.blank) {
    // First frame whose midpoint (g_k + g_k+1) / 2 is at or after `local`.
    auto mid2 = [&](int64_t i) { return FrameGridUs(i, fps_) + FrameGridUs(i + 1, fps_); };
    k = std::max<int64_t>(0, static_cast<int64_t>(static_cast<double>(local) * fps_ / 1e6));
    while (k > 0 && mid2(k - 1) >= 2 * local) {
      --k;
    }
    while (k < pf.count && mid2(k) < 2 * local) {
      ++k;
    }
  } else {
    // The source frames' own midpoints: a seam inside a frame switches to the
    // next piece after the last kept frame's midpoint, never to a source frame
    // outside the piece.
    const int64_t s = p.srcFromUs + local;
    k = std::max<int64_t>(0, TimelineOf(p.source)->FirstSampleAtOrAfterMid(s) - pf.firstSource);
  }
  if (k >= pf.count) {
    return FrameAt(std::min(pf.firstOutFrame + pf.count, frameCount_ - 1), out);
  }
  return FrameInPiece(piece, k, out);
}

Draw Composition::MainDraw(const OutputFrame& frame) const {
  const int k = frame.source;
  const VideoSourceInfo& src = source(k);
  const PieceGeometry& g = geometry_[static_cast<size_t>(frame.piece)];
  Draw d;
  if (src.image) {
    d.source = *src.image;
    d.source.sourceIndex = k;
  } else {
    d.source.kind = DrawKind::Video;
    d.source.sourceIndex = k;
    d.source.frameIndex = frame.sourceFrame;
    d.source.framePtsUs = frame.sourcePtsUs;
    d.source.width = src.width;
    d.source.height = src.height;
    d.source.color = src.color;
    d.source.alpha = AlphaMode::Opaque;
  }
  d.srcRect = g.codedWindow;
  const int rot = src.image ? 0 : NormalizedRotation(src.transform.rotationDegrees);
  const bool quarter = rot == 90 || rot == 270;
  const RectD& dest = g.framing.dest;
  d.dst.cx = dest.x + dest.w / 2.0;
  d.dst.cy = dest.y + dest.h / 2.0;
  // The box is in the source's own orientation; rotated it covers the dest.
  // Explicit height: the even output size may be off the source aspect.
  d.dst.width = quarter ? dest.h : dest.w;
  d.dst.height = quarter ? dest.w : dest.h;
  // The export rotates, then mirrors the upright picture. The box mirrors in
  // its own frame before rotating, which equals that with the opposite angle.
  d.dst.mirror = src.image ? false : src.transform.mirrorHorizontal;
  d.dst.rotationDeg = d.dst.mirror ? (360 - rot) % 360 : rot;
  d.mask.shape = MaskShape::None;
  d.opacity = 1.0;
  d.colour = pieceStages_[static_cast<size_t>(frame.piece)];
  d.tier = 0;
  d.z = 0;
  d.layer = -1;
  return d;
}

BlurBackground Composition::BlurFor(const OutputFrame& frame) const {
  const Draw main = MainDraw(frame);
  const int k = frame.source;
  const VideoSourceInfo& m = source(k);
  const double uw = upright_[static_cast<size_t>(k)][0];
  const double uh = upright_[static_cast<size_t>(k)][1];
  // The whole picture covering the canvas (no crop, no zoom).
  const Framing cover = ComputeFraming(Fit::Fill, std::nullopt, uw, uh, width_, height_);
  const int rot = m.image ? 0 : NormalizedRotation(m.transform.rotationDegrees);
  const bool quarter = rot == 90 || rot == 270;
  BlurBackground b;
  b.radius = blurSigma_;
  b.source = main.source;
  b.srcRect = UprightToCoded(cover.window, uw, uh, rot,
                             m.image ? false : m.transform.mirrorHorizontal, m.width, m.height);
  b.dst = main.dst;
  b.dst.cx = width_ / 2.0;
  b.dst.cy = height_ / 2.0;
  b.dst.width = quarter ? height_ : width_;
  b.dst.height = quarter ? width_ : height_;
  b.colour = pieceStages_[static_cast<size_t>(frame.piece)];
  return b;
}

SourceFrame Composition::LayerFrame(size_t i, int64_t outPtsUs) const {
  const LayerInput& l = input_.layers[i];
  SourceFrame f;
  f.source = l.sourceIndex;
  const Timeline* tl = TimelineOf(l.sourceIndex);
  if (tl == nullptr) return f;
  const int64_t s = l.sourceInUs + (outPtsUs - l.fromUs);
  const int64_t n = tl->frameCount();
  f.frame = std::clamp<int64_t>(tl->FirstSampleAtOrAfterMid(s), 0, n - 1);
  SampleEntry e;
  if (tl->Get(f.frame, &e).ok) f.ptsUs = e.ptsUs;
  return f;
}

bool Composition::LayerDraw(size_t i, const OutputFrame& frame, Draw* out) const {
  const LayerInput& l = input_.layers[i];
  if (frame.outPtsUs < l.fromUs || frame.outPtsUs >= l.toUs || l.opacity <= 0) return false;
  const VideoSourceInfo& src = source(l.sourceIndex);
  const LayerGeometry& g = layerGeometry_[i];
  Draw d;
  if (src.image) {
    d.source = *src.image;
    d.source.sourceIndex = l.sourceIndex;
  } else {
    const SourceFrame sf = LayerFrame(i, frame.outPtsUs);
    d.source.kind = DrawKind::Video;
    d.source.sourceIndex = l.sourceIndex;
    d.source.frameIndex = sf.frame;
    d.source.framePtsUs = sf.ptsUs;
    d.source.width = src.width;
    d.source.height = src.height;
    d.source.color = src.color;
    d.source.alpha = AlphaMode::Opaque;
  }
  d.srcRect = g.codedWindow;
  d.dst = g.dst;
  d.mask = g.mask;
  d.border = g.border;
  d.opacity = l.opacity;
  d.colour = layerStages_[i];
  d.tier = 1;
  d.z = l.z;
  d.layer = static_cast<int>(i);
  *out = d;
  return true;
}

void Composition::VideoFramesFor(const OutputFrame& frame, std::vector<SourceFrame>* out) const {
  out->clear();
  if (!frame.blank) {
    out->push_back({frame.source, frame.sourceFrame, frame.sourcePtsUs});
  }
  for (size_t i = 0; i < input_.layers.size(); ++i) {
    const LayerInput& l = input_.layers[i];
    if (source(l.sourceIndex).image) continue;
    if (frame.outPtsUs < l.fromUs || frame.outPtsUs >= l.toUs || l.opacity <= 0) continue;
    out->push_back(LayerFrame(i, frame.outPtsUs));
  }
  std::stable_sort(out->begin(), out->end(),
                   [](const SourceFrame& a, const SourceFrame& b) { return a.source < b.source; });
}

void Composition::AddTextDraws(const text::TextRun& run, size_t index, int64_t tUs,
                               std::vector<Draw>* out) const {
  const text::TextRequest& q = run.request;
  const int word = run.spec.highlight ? text::ActiveWord(run.spec, tUs) : -1;
  auto push = [&](text::TextLayer layer, const RectD& crop) {
    Draw d;
    d.source.kind = DrawKind::Text;
    d.source.sourceIndex = 0;
    d.source.width = run.layout.width;
    d.source.height = run.layout.height;
    d.source.color = ImageSourceColor();
    d.source.alpha = AlphaMode::Premultiplied;
    d.source.texture = 0;
    d.srcRect = crop;
    d.dst.cx = run.originX + crop.x + crop.w / 2.0;
    d.dst.cy = run.originY + crop.y + crop.h / 2.0;
    d.dst.width = crop.w;
    d.dst.height = crop.h;
    d.mask.shape = MaskShape::None;
    d.opacity = run.spec.opacity;
    d.colour = textStage_;
    d.tier = 3;
    d.z = 0;
    d.layer = static_cast<int>(input_.overlays.size() + index);
    d.text.runId = index;
    d.text.layer = static_cast<int>(layer);
    out->push_back(d);
  };
  const RectD whole{0, 0, static_cast<double>(run.layout.width),
                    static_cast<double>(run.layout.height)};
  if (text::SeparateBox(q)) push(text::TextLayer::Back, whole);
  if (word >= 0 && q.hasHighlightBox) {
    for (const RectD& c : text::HighlightBoxCrops(run, word)) push(text::TextLayer::WordBox, c);
  }
  push(text::TextLayer::Text, whole);
  if (word >= 0 && q.hasHighlightColor) {
    for (const RectD& c : text::HighlightTextCrops(run, word)) push(text::TextLayer::Highlight, c);
  }
}

Result<Scene> Composition::SceneFor(const OutputFrame& frame) const {
  Result<Scene> r;
  if (frame.piece < 0 || static_cast<size_t>(frame.piece) >= pieces_.size()) {
    r.status = Status::Fail(kErrFrameOutOfRange, "scene: piece");
    return r;
  }
  Scene& s = r.value;
  const bool still = input_.plan.pieces[static_cast<size_t>(frame.piece)].still();
  s.outPtsUs = frame.outPtsUs;
  s.outFrame = frame.index;
  s.piece = frame.piece;
  s.blank = frame.blank && !still;
  s.canvas.width = width_;
  s.canvas.height = height_;
  s.canvas.background.kind = BackgroundKind::Color;
  s.canvas.background.color = background_;
  s.output = input_.output;
  if (!frame.blank || still) {
    s.draws.push_back(MainDraw(frame));
    // E23: a blurred copy of the picture where the picture leaves the canvas bare.
    if (!still && input_.canvas.background == BackgroundKind::Blur && blurSigma_ > 0 &&
        !geometry_[static_cast<size_t>(frame.piece)].framing.coversCanvas) {
      s.canvas.background.kind = BackgroundKind::Blur;
      s.canvas.background.blur = BlurFor(frame);
    }
  }
  // E24: layers over the segment, by z.
  for (size_t i = 0; i < input_.layers.size(); ++i) {
    Draw d;
    if (LayerDraw(i, frame, &d)) s.draws.push_back(d);
  }
  // E3: visible for from <= pts < to on the output timeline, blanks
  // included; listed later = drawn on top.
  for (size_t i = 0; i < input_.overlays.size(); ++i) {
    const OverlayInput& o = input_.overlays[i];
    if (frame.outPtsUs < o.spec.fromUs || frame.outPtsUs >= o.spec.toUs) {
      continue;
    }
    Draw d;
    d.source = o.image;
    d.srcRect = {0, 0, static_cast<double>(o.image.width),
                 static_cast<double>(o.image.height)};
    d.dst.cx = (o.spec.x + o.spec.w / 2.0) * width_;
    d.dst.cy = (o.spec.y + o.spec.h / 2.0) * height_;
    d.dst.width = o.spec.w * width_;
    d.dst.height = o.spec.h * height_;
    d.mask.shape = MaskShape::None;
    d.opacity = o.spec.opacity;
    d.colour = overlayStages_[i];
    d.tier = 2;
    d.z = 0;
    d.layer = static_cast<int>(i);
    s.draws.push_back(d);
  }
  if (textRuns_) {
    for (size_t i = 0; i < textRuns_->size(); ++i) {
      const text::TextRun& run = (*textRuns_)[i];
      if (frame.outPtsUs < run.spec.fromUs || frame.outPtsUs >= run.spec.toUs) {
        continue;
      }
      AddTextDraws(run, i, frame.outPtsUs, &s.draws);
    }
  }
  std::stable_sort(s.draws.begin(), s.draws.end(), [](const Draw& a, const Draw& b) {
    return a.tier != b.tier ? a.tier < b.tier : a.z < b.z;
  });
  return r;
}

Result<Scene> Composition::SceneAt(int64_t tUs) const {
  OutputFrame f;
  auto st = FrameNear(tUs, &f);
  if (!st.ok) {
    Result<Scene> r;
    r.status = st;
    return r;
  }
  return SceneFor(f);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
