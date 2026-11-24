#include "compose/SceneBuilder.h"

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
constexpr double kMaxBlurRadius = 256.0;
constexpr double kMaxCropZoom = 32.0;

bool ValidFraction(double v) { return std::isfinite(v) && v >= 0.0 && v <= 1.0; }

Status Invalid(const std::string& message) {
  return Status::Fail(kErrInvalidArgument, message);
}

Status NotYet(const std::string& what, const char* phase) {
  return Invalid("composition: " + what + " is not supported yet (" + phase + ")");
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
  if (!std::isfinite(cv.blurRadius) || cv.blurRadius < 0 || cv.blurRadius > kMaxBlurRadius) {
    return Invalid("composition: canvas blur radius must be 0.." +
                   std::to_string(static_cast<int>(kMaxBlurRadius)));
  }
  return Status::Ok();
}

Status ParseFraming(const std::vector<double>& wire, size_t pieces, FramingSpec* out) {
  *out = FramingSpec{};
  if (wire.empty()) {
    return Status::Ok();
  }
  constexpr size_t kHeader = 7;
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
  out->canvas.background = wire[2] >= 0.5 ? BackgroundKind::Blur : BackgroundKind::Color;
  out->canvas.color = {wire[3], wire[4], wire[5]};
  out->canvas.blurRadius = wire[6];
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
  int64_t cursor = 0;
  for (ExportPiece& p : plan->pieces) {
    p.outStartUs = cursor;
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

Result<Composition> Composition::Prepare(CompositionInput input) {
  Result<Composition> r;
  auto fail = [&](Status st) {
    r.status = std::move(st);
    return r;
  };
  if (input.plan.pieces.empty()) {
    return fail(Invalid("composition: empty plan"));
  }
  if (!input.layers.empty()) {
    return fail(NotYet("layers", "E24"));
  }
  if (!input.sources.empty() || input.main.image.has_value()) {
    return fail(NotYet("further sources and stills", "E24"));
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
    if (look.sourceIndex != 0) {
      return fail(NotYet("a per-piece source", "E24"));
    }
    if (look.crop.has_value()) {
      const CropSpec& c = *look.crop;
      if (!ValidFraction(c.x) || !ValidFraction(c.y) || !std::isfinite(c.zoom) || c.zoom < 1.0 ||
          c.zoom > kMaxCropZoom) {
        return fail(Invalid("composition: crop x, y must be 0..1 and zoom 1.." +
                            std::to_string(static_cast<int>(kMaxCropZoom))));
      }
    }
    if (look.colour.any()) {
      return fail(NotYet("per-piece colour operations", "E25"));
    }
  }
  const VideoSourceInfo& main = input.main;
  if (main.width <= 0 || main.height <= 0) {
    return fail(Invalid("composition: main source size"));
  }
  const bool hasSource = input.plan.hasSource();
  if (hasSource && (main.timeline == nullptr || main.timeline->empty())) {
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
  c.fps_ = input.fps > 0 ? input.fps : ExportFps(main.timeline, main.nominalFps);
  CanvasOutputSize(input.canvas, main.displayWidth, main.displayHeight, main.width, main.height,
                   main.transform.rotationDegrees, input.maxSide, &c.width_, &c.height_);
  UprightSize(main.displayWidth, main.displayHeight, main.width, main.height,
              main.transform.rotationDegrees, &c.uprightWidth_, &c.uprightHeight_);
  {
    // The blur's sigma follows the output size (a thumbnail looks like the export).
    int bw = 0;
    int bh = 0;
    CanvasOutputSize(input.canvas, main.displayWidth, main.displayHeight, main.width, main.height,
                     main.transform.rotationDegrees, 0, &bw, &bh);
    c.blurSigma_ = input.canvas.blurRadius *
                   (static_cast<double>(c.width_) / bw + static_cast<double>(c.height_) / bh) / 2.0;
  }
  SnapPlanToFrames(main.timeline, c.fps_, &input.plan);

  int64_t total = 0;
  c.pieces_.reserve(input.plan.pieces.size());
  for (const ExportPiece& p : input.plan.pieces) {
    PieceFrames pf;
    pf.firstOutFrame = total;
    if (p.blank) {
      pf.count = SnappedBlankFrames(p.blankUs, c.fps_);
    } else {
      int64_t first = 0;
      int64_t past = 0;
      PieceFrameRange(*main.timeline, p.srcFromUs, p.srcToUs, &first, &past);
      pf.firstSource = first;
      pf.count = past - first;
    }
    total += pf.count;
    c.pieces_.push_back(pf);
  }
  c.frameCount_ = total;

  // E23: where the picture goes on the canvas, per piece.
  c.geometry_.resize(input.plan.pieces.size());
  for (size_t i = 0; i < input.plan.pieces.size(); ++i) {
    if (input.plan.pieces[i].blank) {
      continue;
    }
    const bool framed = !input.looks.empty() &&
                        (input.looks[i].fit != Fit::Stretch || input.looks[i].crop.has_value());
    PieceGeometry& g = c.geometry_[i];
    if (!framed && input.canvas.width == 0) {
      // Today's export: the whole picture on the whole canvas, exactly.
      g.framing = ComputeFraming(Fit::Stretch, std::nullopt, c.uprightWidth_, c.uprightHeight_,
                                 c.width_, c.height_);
    } else {
      // A canvas or a crop without a fit fills (covers) the canvas.
      const Fit fit = input.looks.empty() || input.looks[i].fit == Fit::Stretch
                          ? Fit::Fill
                          : input.looks[i].fit;
      const std::optional<CropSpec> crop =
          input.looks.empty() ? std::nullopt : input.looks[i].crop;
      g.framing = ComputeFraming(fit, crop, c.uprightWidth_, c.uprightHeight_, c.width_,
                                 c.height_);
    }
    g.codedWindow = UprightToCoded(g.framing.window, c.uprightWidth_, c.uprightHeight_,
                                   main.transform.rotationDegrees,
                                   main.transform.mirrorHorizontal, main.width, main.height);
  }

  if (hasSource) {
    auto st = BuildColorStage(main.color, input.output,
                              input.looks.empty() ? ColorOps{} : input.looks[0].colour,
                              &c.mainStage_);
    if (!st.ok) {
      return fail(st);
    }
  }
  c.overlayStages_.resize(input.overlays.size());
  for (size_t i = 0; i < input.overlays.size(); ++i) {
    auto st = BuildColorStage(input.overlays[i].image.color, input.output, {},
                              &c.overlayStages_[i]);
    if (!st.ok) {
      return fail(st);
    }
  }
  {
    // Text is SDR graphics: sRGB, and on HDR output at graphics white (203 nits).
    auto tst = BuildColorStage(ImageSourceColor(), input.output, {}, &c.textStage_);
    if (!tst.ok) {
      return fail(tst);
    }
    auto runs = std::make_shared<text::TextRunList>();
    tst = text::PrepareTextRuns(input.texts, c.width_, c.height_, input.textRasterizer,
                                runs.get());
    if (!tst.ok) {
      return fail(tst);
    }
    c.textRuns_ = std::move(runs);
  }
  Vec3 bg;
  auto st = EncodeGraphicsColor(input.canvas.color, input.output, &bg);
  if (!st.ok) {
    return fail(st);
  }
  c.background_ = {bg[0], bg[1], bg[2], 1.0};
  c.input_ = std::move(input);
  r.value = std::move(c);
  return r;
}

Status Composition::FrameInPiece(size_t piece, int64_t k, OutputFrame* out) const {
  const ExportPiece& p = input_.plan.pieces[piece];
  const PieceFrames& pf = pieces_[piece];
  OutputFrame f;
  f.index = pf.firstOutFrame + k;
  f.piece = static_cast<int>(piece);
  f.blank = p.blank;
  if (p.blank) {
    f.outPtsUs = p.outStartUs + FrameGridUs(k, fps_);
  } else {
    f.sourceFrame = pf.firstSource + k;
    SampleEntry s;
    auto st = input_.main.timeline->Get(f.sourceFrame, &s);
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
    k = std::max<int64_t>(0, input_.main.timeline->FirstSampleAtOrAfterMid(s) -
                                 pf.firstSource);
  }
  if (k >= pf.count) {
    return FrameAt(std::min(pf.firstOutFrame + pf.count, frameCount_ - 1), out);
  }
  return FrameInPiece(piece, k, out);
}

Draw Composition::MainDraw(const OutputFrame& frame) const {
  const VideoSourceInfo& main = input_.main;
  const PieceGeometry& g = geometry_[static_cast<size_t>(frame.piece)];
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.sourceIndex = 0;
  d.source.frameIndex = frame.sourceFrame;
  d.source.framePtsUs = frame.sourcePtsUs;
  d.source.width = main.width;
  d.source.height = main.height;
  d.source.color = main.color;
  d.source.alpha = AlphaMode::Opaque;
  d.srcRect = g.codedWindow;
  const int rot = NormalizedRotation(main.transform.rotationDegrees);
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
  d.dst.mirror = main.transform.mirrorHorizontal;
  d.dst.rotationDeg = d.dst.mirror ? (360 - rot) % 360 : rot;
  d.mask.shape = MaskShape::None;
  d.opacity = 1.0;
  d.colour = mainStage_;
  d.z = 0;
  d.layer = -1;
  return d;
}

BlurBackground Composition::BlurFor(const OutputFrame& frame) const {
  const Draw main = MainDraw(frame);
  // The whole picture covering the canvas (no crop, no zoom).
  const Framing cover = ComputeFraming(Fit::Fill, std::nullopt, uprightWidth_, uprightHeight_,
                                       width_, height_);
  const VideoSourceInfo& m = input_.main;
  const int rot = NormalizedRotation(m.transform.rotationDegrees);
  const bool quarter = rot == 90 || rot == 270;
  BlurBackground b;
  b.radius = blurSigma_;
  b.source = main.source;
  b.srcRect = UprightToCoded(cover.window, uprightWidth_, uprightHeight_, rot,
                             m.transform.mirrorHorizontal, m.width, m.height);
  b.dst = main.dst;
  b.dst.cx = width_ / 2.0;
  b.dst.cy = height_ / 2.0;
  b.dst.width = quarter ? height_ : width_;
  b.dst.height = quarter ? width_ : height_;
  b.colour = mainStage_;
  return b;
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
    d.z = 2;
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
  s.outPtsUs = frame.outPtsUs;
  s.outFrame = frame.index;
  s.piece = frame.piece;
  s.blank = frame.blank;
  s.canvas.width = width_;
  s.canvas.height = height_;
  s.canvas.background.kind = BackgroundKind::Color;
  s.canvas.background.color = background_;
  s.output = input_.output;
  if (!frame.blank) {
    s.draws.push_back(MainDraw(frame));
    // E23: a blurred copy of the picture where the picture leaves the canvas bare.
    if (input_.canvas.background == BackgroundKind::Blur && blurSigma_ > 0 &&
        !geometry_[static_cast<size_t>(frame.piece)].framing.coversCanvas) {
      s.canvas.background.kind = BackgroundKind::Blur;
      s.canvas.background.blur = BlurFor(frame);
    }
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
    d.z = 1;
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
  std::stable_sort(s.draws.begin(), s.draws.end(),
                   [](const Draw& a, const Draw& b) { return a.z < b.z; });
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
