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

void ExportOutputSize(int displayWidth, int displayHeight, int codedWidth,
                      int codedHeight, int rotationDegrees, int maxSide, int* w,
                      int* h) {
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
  if (maxSide > 0) {
    const int longest = std::max(dw, dh);
    if (longest > maxSide && longest > 0) {
      dw = std::max(2, dw * maxSide / longest);
      dh = std::max(2, dh * maxSide / longest);
    }
  }
  EvenDim(&dw);
  EvenDim(&dh);
  *w = dw;
  *h = dh;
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
  if (input.canvas.width != 0 || input.canvas.height != 0 ||
      input.canvas.background != BackgroundKind::Color || input.canvas.blurRadius != 0) {
    return fail(NotYet("a canvas size or blur background", "E23"));
  }
  if (!input.looks.empty() && input.looks.size() != input.plan.pieces.size()) {
    return fail(Invalid("composition: looks must have one entry per piece"));
  }
  for (const PieceLook& look : input.looks) {
    if (look.sourceIndex != 0) {
      return fail(NotYet("a per-piece source", "E24"));
    }
    if (look.fit != Fit::Stretch || look.crop.has_value()) {
      return fail(NotYet("per-piece fit or crop", "E23"));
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
  ExportOutputSize(main.displayWidth, main.displayHeight, main.width, main.height,
                   main.transform.rotationDegrees, input.maxSide, &c.width_, &c.height_);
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
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.sourceIndex = 0;
  d.source.frameIndex = frame.sourceFrame;
  d.source.framePtsUs = frame.sourcePtsUs;
  d.source.width = main.width;
  d.source.height = main.height;
  d.source.color = main.color;
  d.source.alpha = AlphaMode::Opaque;
  d.srcRect = {0, 0, static_cast<double>(main.width), static_cast<double>(main.height)};
  const int rot = NormalizedRotation(main.transform.rotationDegrees);
  const bool quarter = rot == 90 || rot == 270;
  d.dst.cx = width_ / 2.0;
  d.dst.cy = height_ / 2.0;
  // The box is in the source's own orientation; rotated it fills the canvas.
  // Explicit height: the even output size may be off the source aspect.
  d.dst.width = quarter ? height_ : width_;
  d.dst.height = quarter ? width_ : height_;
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
