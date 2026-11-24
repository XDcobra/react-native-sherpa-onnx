// SceneBuilder: export plan + output time -> Scene, at parity with today's
// export: segments in any order, seams inside a frame, a piece shorter than a
// frame, blanks, rotation, maxSide, E3 overlays with their time windows.
// `compose_export_parity_test.cpp` checks the same against the real export.

#include "compose/SceneBuilder.h"

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

constexpr int64_t kF = 33333;  // one frame at 30 fps, as the fixtures

std::vector<SampleEntry> Cfr(int frames, int64_t step = kF) {
  std::vector<SampleEntry> s(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    s[i].ptsUs = i * step;
    s[i].dtsUs = s[i].ptsUs;
    s[i].flags = i % 10 == 0 ? kSampleKey : 0;
  }
  return s;
}

struct Clip {
  Timeline timeline;
  VideoSourceInfo info;
  explicit Clip(std::vector<SampleEntry> samples, int w = 320, int h = 240) {
    timeline.AssignImmutable(std::move(samples));
    info.timeline = &timeline;
    info.width = w;
    info.height = h;
    info.displayWidth = w;
    info.displayHeight = h;
    info.nominalFps = {30, 1};
  }
};

CompositionInput Input(const Clip& clip, std::vector<ExportRange> ranges) {
  CompositionInput in;
  in.main = clip.info;
  const Status st = BuildExportPlan(ranges, clip.timeline.startUs(),
                                    clip.timeline.endUs(), &in.plan);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return in;
}

Composition Prepared(CompositionInput in) {
  auto c = Composition::Prepare(std::move(in));
  EXPECT_TRUE(c.ok()) << c.status.errorMessage;
  return c.value;
}

/** Source frame per output frame; -1 for blank frames. */
std::vector<int64_t> SourceFrames(const Composition& c) {
  std::vector<int64_t> out;
  for (int64_t k = 0; k < c.frameCount(); ++k) {
    OutputFrame f;
    EXPECT_TRUE(c.FrameAt(k, &f).ok);
    out.push_back(f.blank ? -1 : f.sourceFrame);
  }
  return out;
}

std::vector<int64_t> OutPts(const Composition& c) {
  std::vector<int64_t> out;
  for (int64_t k = 0; k < c.frameCount(); ++k) {
    OutputFrame f;
    EXPECT_TRUE(c.FrameAt(k, &f).ok);
    out.push_back(f.outPtsUs);
  }
  return out;
}

/** Canvas position of a point given in the draw's source pixels. */
std::array<double, 2> ToCanvas(const Draw& d, double sx, double sy) {
  const double h = ResolvedHeight(d.dst, d.srcRect);
  double lx = ((sx - d.srcRect.x) / d.srcRect.w - 0.5) * d.dst.width;
  const double ly = ((sy - d.srcRect.y) / d.srcRect.h - 0.5) * h;
  if (d.dst.mirror) {
    lx = -lx;
  }
  const double a = d.dst.rotationDeg * M_PI / 180.0;
  return {d.dst.cx + lx * std::cos(a) - ly * std::sin(a),
          d.dst.cy + lx * std::sin(a) + ly * std::cos(a)};
}

}  // namespace

// --- Plan timing helpers: the export's rules -----------------------------------

TEST(ComposeSceneBuilder, PlanTimingHelpersFollowTheExport) {
  EXPECT_EQ(FrameGridUs(4, 30), 133333);
  EXPECT_EQ(FrameGridUs(3, 30), 100000);
  EXPECT_EQ(BlankFrameCount(4 * kF, 30), 4);
  EXPECT_EQ(BlankFrameCount(1, 30), 1) << "shorter than half a frame: one frame";
  EXPECT_EQ(BlankFrameCount(25000, 30), 1) << "midpoint 16667 lies in it, the next does not";
  EXPECT_EQ(BlankFrameCount(50001, 30), 2);
  EXPECT_EQ(ExportFps(nullptr, {30000, 1001}), 30);
  EXPECT_EQ(ExportFps(nullptr, {25, 1}), 25);
  Timeline tl;
  tl.AssignImmutable(Cfr(50, 20000));  // 50 fps, no nominal rate
  EXPECT_EQ(ExportFps(&tl, {0, 1}), 50);
  EXPECT_EQ(ExportFps(nullptr, {0, 1}), 30);
  int w = 0;
  int h = 0;
  ExportOutputSize(1920, 1080, 1920, 1080, 0, 0, &w, &h);
  EXPECT_EQ(w, 1920);
  EXPECT_EQ(h, 1080);
  ExportOutputSize(1920, 1080, 1920, 1080, 0, 641, &w, &h);
  EXPECT_EQ(w, 640) << "641 * 1920 / 1920 truncated, then even";
  EXPECT_EQ(h, 360);
  ExportOutputSize(0, 0, 1920, 1080, 90, 0, &w, &h);
  EXPECT_EQ(w, 1080) << "coded size rotated when there is no display size";
  EXPECT_EQ(h, 1920);
  ExportOutputSize(1080, 1920, 1920, 1080, 90, 500, &w, &h);
  EXPECT_EQ(w, 280);
  EXPECT_EQ(h, 500);
  ExportOutputSize(3, 1, 3, 1, 0, 0, &w, &h);
  EXPECT_EQ(w, 2);
  EXPECT_EQ(h, 2) << "at least 2, even";
}

TEST(ComposeSceneBuilder, PieceFrameRangeIsTheMidpointRule) {
  Timeline tl;
  tl.AssignImmutable(Cfr(30));
  int64_t first = 0;
  int64_t past = 0;
  PieceFrameRange(tl, 10 * kF, 15 * kF, &first, &past);
  EXPECT_EQ(first, 10);
  EXPECT_EQ(past, 15);
  // Boundaries inside frames: a frame belongs where its midpoint does.
  PieceFrameRange(tl, static_cast<int64_t>(2.4 * kF), static_cast<int64_t>(5.6 * kF),
                  &first, &past);
  EXPECT_EQ(first, 2);
  EXPECT_EQ(past, 6);
  // Shorter than a frame, no midpoint inside: the frame covering the start.
  PieceFrameRange(tl, static_cast<int64_t>(7.6 * kF), static_cast<int64_t>(7.9 * kF),
                  &first, &past);
  EXPECT_EQ(first, 7);
  EXPECT_EQ(past, 8);
}

// --- Segments ---------------------------------------------------------------------

TEST(ComposeSceneBuilder, SegmentsInAnyOrderOnOneOutputTimeline) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(Input(clip, {{20 * kF, 25 * kF}, {0, 5 * kF}}));
  EXPECT_EQ(c.frameCount(), 10);
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{20, 21, 22, 23, 24, 0, 1, 2, 3, 4}));
  EXPECT_EQ(OutPts(c),
            (std::vector<int64_t>{0, kF, 2 * kF, 3 * kF, 4 * kF, 5 * kF, 6 * kF,
                                  7 * kF, 8 * kF, 9 * kF}));
  EXPECT_EQ(c.durationUs(), 10 * kF);
  // Repeated and backwards ranges.
  const Composition r = Prepared(Input(clip, {{5 * kF, 7 * kF}, {5 * kF, 7 * kF}, {2 * kF, 3 * kF}}));
  EXPECT_EQ(SourceFrames(r), (std::vector<int64_t>{5, 6, 5, 6, 2}));
}

TEST(ComposeSceneBuilder, SceneOfASourceFrameIsOneFullCanvasVideoDraw) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(Input(clip, {{20 * kF, 25 * kF}, {0, 5 * kF}}));
  auto s = c.SceneAt(6 * kF);
  ASSERT_TRUE(s.ok()) << s.status.errorMessage;
  EXPECT_EQ(s.value.outFrame, 6);
  EXPECT_EQ(s.value.outPtsUs, 6 * kF);
  EXPECT_EQ(s.value.piece, 1);
  EXPECT_FALSE(s.value.blank);
  EXPECT_EQ(s.value.canvas.width, 320);
  EXPECT_EQ(s.value.canvas.height, 240);
  EXPECT_DOUBLE_EQ(s.value.canvas.background.color.r, 0.0);
  ASSERT_EQ(s.value.draws.size(), 1u);
  const Draw& d = s.value.draws[0];
  EXPECT_EQ(d.source.kind, DrawKind::Video);
  EXPECT_EQ(d.source.sourceIndex, 0);
  EXPECT_EQ(d.source.frameIndex, 1);
  EXPECT_EQ(d.source.framePtsUs, kF);
  EXPECT_EQ(d.source.alpha, AlphaMode::Opaque);
  EXPECT_EQ(d.source.texture, 0u) << "video textures are bound per frame";
  EXPECT_DOUBLE_EQ(d.srcRect.w, 320);
  EXPECT_DOUBLE_EQ(d.srcRect.h, 240);
  EXPECT_DOUBLE_EQ(d.dst.cx, 160);
  EXPECT_DOUBLE_EQ(d.dst.cy, 120);
  EXPECT_DOUBLE_EQ(d.dst.width, 320);
  EXPECT_DOUBLE_EQ(ResolvedHeight(d.dst, d.srcRect), 240);
  EXPECT_EQ(d.mask.shape, MaskShape::None) << "hard edges: no darkened border";
  EXPECT_DOUBLE_EQ(d.opacity, 1.0);
  EXPECT_TRUE(d.colour.identity);
}

TEST(ComposeSceneBuilder, SeamInsideAFrame) {
  Clip clip(Cfr(30));
  // Both cuts fall inside frames: [2.4, 5.6) keeps 2..5, [10.3, 12.2) keeps 10, 11.
  const Composition c = Prepared(
      Input(clip, {{static_cast<int64_t>(2.4 * kF), static_cast<int64_t>(5.6 * kF)},
                   {static_cast<int64_t>(10.3 * kF), static_cast<int64_t>(12.2 * kF)}}));
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{2, 3, 4, 5, 10, 11}));
  EXPECT_EQ(OutPts(c), (std::vector<int64_t>{0, kF, 2 * kF, 3 * kF, 4 * kF, 5 * kF}));
  // Within the last frame of the first piece: up to its midpoint it shows
  // source 5, after it the first frame of the next piece. Never source 6,
  // which lies outside both pieces.
  OutputFrame f;
  ASSERT_TRUE(c.FrameNear(3 * kF + kF / 2 - 1, &f).ok);
  EXPECT_EQ(f.sourceFrame, 5);
  ASSERT_TRUE(c.FrameNear(3 * kF + kF / 2 + 1, &f).ok);
  EXPECT_EQ(f.sourceFrame, 10);
  EXPECT_EQ(f.piece, 1);
  EXPECT_EQ(f.outPtsUs, 4 * kF);
  for (int64_t t = 0; t < c.durationUs(); t += 1000) {
    ASSERT_TRUE(c.FrameNear(t, &f).ok);
    EXPECT_TRUE(f.sourceFrame == 2 || f.sourceFrame == 3 || f.sourceFrame == 4 ||
                f.sourceFrame == 5 || f.sourceFrame == 10 || f.sourceFrame == 11)
        << t << " -> " << f.sourceFrame;
  }
}

TEST(ComposeSceneBuilder, OnePieceShorterThanAFrame) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(
      Input(clip, {{static_cast<int64_t>(7.6 * kF), static_cast<int64_t>(7.9 * kF)},
                   {0, 2 * kF}}));
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{7, 0, 1}));
  // The piece is snapped to the whole frame it keeps.
  EXPECT_EQ(c.plan().pieces[0].srcFromUs, 7 * kF);
  EXPECT_EQ(c.plan().pieces[0].srcToUs, 8 * kF);
  EXPECT_EQ(OutPts(c), (std::vector<int64_t>{0, kF, 2 * kF}));
}

TEST(ComposeSceneBuilder, OneFramePieceAtTheClipEnd) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(Input(clip, {{29 * kF, 30 * kF}}));
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{29}));
  EXPECT_EQ(c.durationUs(), kF) << "the last frame lasts the previous distance";
}

TEST(ComposeSceneBuilder, VariableFrameRateKeepsSourceSpacing) {
  std::vector<SampleEntry> s = Cfr(10);
  const int64_t pts[] = {0, 30000, 70000, 100000, 140000, 170000, 200000, 240000, 270000, 300000};
  for (int i = 0; i < 10; ++i) {
    s[i].ptsUs = pts[i];
    s[i].dtsUs = pts[i];
  }
  Clip clip(std::move(s));
  const Composition c = Prepared(Input(clip, {{100000, 240000}}));
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{3, 4, 5, 6}));
  EXPECT_EQ(OutPts(c), (std::vector<int64_t>{0, 40000, 70000, 100000}));
  EXPECT_EQ(c.durationUs(), 140000);
}

// --- Blanks ------------------------------------------------------------------------

TEST(ComposeSceneBuilder, BlanksAreWholeFramesOnTheOutputGrid) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(Input(
      clip, {ExportRange::Blank(4 * kF), {10 * kF, 15 * kF}, ExportRange::Blank(3 * kF),
             {20 * kF, 23 * kF}, ExportRange::Blank(2 * kF)}));
  // The same frames and times as the export test of today's CPU path.
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{-1, -1, -1, -1, 10, 11, 12, 13, 14, -1,
                                                   -1, -1, 20, 21, 22, -1, -1}));
  const std::vector<int64_t> pts = OutPts(c);
  ASSERT_EQ(pts.size(), 17u);
  EXPECT_EQ(pts[1], 33333);
  EXPECT_EQ(pts[2], 66667);
  EXPECT_EQ(pts[4], 133333);
  EXPECT_EQ(pts[9], 133333 + 5 * kF);
  EXPECT_EQ(pts[12], 133333 + 5 * kF + 100000);
  EXPECT_EQ(pts[15], 133333 + 8 * kF + 100000);
  auto s = c.SceneAt(pts[2]);
  ASSERT_TRUE(s.ok());
  EXPECT_TRUE(s.value.blank);
  EXPECT_EQ(s.value.piece, 0);
  EXPECT_TRUE(s.value.draws.empty());
  EXPECT_DOUBLE_EQ(s.value.canvas.background.color.r, 0.0);
  EXPECT_DOUBLE_EQ(s.value.canvas.background.color.a, 1.0);
}

TEST(ComposeSceneBuilder, BlankIsBlackInTheConfiguredRange) {
  Clip clip(Cfr(10));
  for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
    CompositionInput in = Input(clip, {ExportRange::Blank(2 * kF)});
    in.output.range = range;
    const Composition c = Prepared(std::move(in));
    auto s = c.SceneAt(0);
    ASSERT_TRUE(s.ok());
    const Rgba& bg = s.value.canvas.background.color;
    YuvPlaneFormat f;
    f.matrix = s.value.output.matrix;
    f.range = s.value.output.range;
    RgbToYuvParams p;
    ASSERT_TRUE(MakeRgbToYuv(f, &p));
    const Vec3 yuv = EvaluateRgbToYuv(p, {bg.r, bg.g, bg.b});
    EXPECT_EQ(std::lround(yuv[0] * 255), range == ColorRange::Full ? 0 : 16);
    EXPECT_EQ(std::lround(yuv[1] * 255), 128);
    EXPECT_EQ(std::lround(yuv[2] * 255), 128);
  }
}

TEST(ComposeSceneBuilder, BlanksOnlyNeedNoTimeline) {
  CompositionInput in;
  in.main.width = 64;
  in.main.height = 48;
  in.main.nominalFps = {25, 1};
  ASSERT_TRUE(BuildExportPlan({ExportRange::Blank(100000), ExportRange::Blank(10)}, 0,
                              1, &in.plan)
                  .ok);
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(c.fps(), 25);
  // 100 ms at 25 fps: midpoints 20 and 60 ms lie in it, 100 ms does not, so
  // 2 frames; a 10 us blank still holds one frame.
  EXPECT_EQ(c.frameCount(), 3);
  EXPECT_EQ(SourceFrames(c), (std::vector<int64_t>{-1, -1, -1}));
  EXPECT_EQ(OutPts(c), (std::vector<int64_t>{0, 40000, 80000}));
  EXPECT_EQ(c.durationUs(), 120000);
}

// --- Geometry: rotation, mirror, maxSide ------------------------------------------

TEST(ComposeSceneBuilder, RotationMapsTheCodedFrameOntoTheUprightCanvas) {
  for (int rot : {0, 90, 180, 270}) {
    Clip clip(Cfr(5), 1920, 1080);
    clip.info.transform.rotationDegrees = rot;
    const bool quarter = rot == 90 || rot == 270;
    clip.info.displayWidth = quarter ? 1080 : 1920;
    clip.info.displayHeight = quarter ? 1920 : 1080;
    const Composition c = Prepared(Input(clip, {{0, 5 * kF}}));
    EXPECT_EQ(c.width(), clip.info.displayWidth) << rot;
    EXPECT_EQ(c.height(), clip.info.displayHeight) << rot;
    auto s = c.SceneAt(0);
    ASSERT_TRUE(s.ok());
    ASSERT_EQ(s.value.draws.size(), 1u);
    const Draw& d = s.value.draws[0];
    EXPECT_DOUBLE_EQ(d.dst.rotationDeg, rot);
    EXPECT_FALSE(d.dst.mirror);
    // Clockwise display rotation: the coded top-left corner lands at the
    // canvas top-left (0), top-right (90), bottom-right (180), bottom-left (270).
    const auto tl = ToCanvas(d, 0, 0);
    const double W = c.width();
    const double H = c.height();
    const std::array<double, 2> want = rot == 0 ? std::array<double, 2>{0, 0}
                                     : rot == 90 ? std::array<double, 2>{W, 0}
                                     : rot == 180 ? std::array<double, 2>{W, H}
                                                  : std::array<double, 2>{0, H};
    EXPECT_NEAR(tl[0], want[0], 1e-9) << rot;
    EXPECT_NEAR(tl[1], want[1], 1e-9) << rot;
    // The opposite corner lands on the opposite canvas corner.
    const auto br = ToCanvas(d, 1920, 1080);
    EXPECT_NEAR(br[0], W - want[0], 1e-9) << rot;
    EXPECT_NEAR(br[1], H - want[1], 1e-9) << rot;
  }
}

TEST(ComposeSceneBuilder, MirrorIsAppliedAfterTheRotation) {
  // Today's export rotates, then mirrors the upright picture horizontally.
  Clip clip(Cfr(5), 1920, 1080);
  clip.info.transform.rotationDegrees = 90;
  clip.info.transform.mirrorHorizontal = true;
  clip.info.displayWidth = 1080;
  clip.info.displayHeight = 1920;
  const Composition c = Prepared(Input(clip, {{0, 5 * kF}}));
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  const Draw& d = s.value.draws[0];
  // Rotated 90: coded (0, 0) at canvas top-right; mirrored: top-left.
  const auto tl = ToCanvas(d, 0, 0);
  EXPECT_NEAR(tl[0], 0, 1e-9);
  EXPECT_NEAR(tl[1], 0, 1e-9);
  // Coded top-right (1920, 0) rotated 90 is canvas bottom-right, mirrored bottom-left.
  const auto tr = ToCanvas(d, 1920, 0);
  EXPECT_NEAR(tr[0], 0, 1e-9);
  EXPECT_NEAR(tr[1], 1920, 1e-9);
}

TEST(ComposeSceneBuilder, MaxSideScalesTheCanvasAndTheDrawFillsIt) {
  Clip clip(Cfr(5), 1920, 1080);
  CompositionInput in = Input(clip, {{0, 5 * kF}});
  in.maxSide = 500;
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(c.width(), 500);
  EXPECT_EQ(c.height(), 280) << "281 truncated to even: not the source aspect";
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  const Draw& d = s.value.draws[0];
  const auto tl = ToCanvas(d, 0, 0);
  const auto br = ToCanvas(d, 1920, 1080);
  EXPECT_NEAR(tl[0], 0, 1e-9);
  EXPECT_NEAR(tl[1], 0, 1e-9);
  EXPECT_NEAR(br[0], 500, 1e-9);
  EXPECT_NEAR(br[1], 280, 1e-9) << "explicit height: the canvas is filled exactly";

  Clip rotated(Cfr(5), 1920, 1080);
  rotated.info.transform.rotationDegrees = 270;
  rotated.info.displayWidth = 1080;
  rotated.info.displayHeight = 1920;
  CompositionInput rin = Input(rotated, {{0, 5 * kF}});
  rin.maxSide = 640;
  const Composition rc = Prepared(std::move(rin));
  EXPECT_EQ(rc.width(), 360);
  EXPECT_EQ(rc.height(), 640);
  auto rs = rc.SceneAt(0);
  ASSERT_TRUE(rs.ok());
  const auto rtl = ToCanvas(rs.value.draws[0], 0, 0);
  EXPECT_NEAR(rtl[0], 0, 1e-9);
  EXPECT_NEAR(rtl[1], 640, 1e-9);
}

// --- E3 overlays ---------------------------------------------------------------------

namespace {

OverlayInput Overlay(int64_t from, int64_t to, double x, double y, double w, double h,
                     double opacity, uint32_t texture) {
  OverlayInput o;
  o.spec.imagePath = "unused.png";
  o.spec.fromUs = from;
  o.spec.toUs = to;
  o.spec.x = x;
  o.spec.y = y;
  o.spec.w = w;
  o.spec.h = h;
  o.spec.opacity = opacity;
  o.image.kind = DrawKind::Image;
  o.image.width = 8;
  o.image.height = 4;
  o.image.texture = texture;
  o.image.alpha = AlphaMode::Premultiplied;
  o.image.color = ImageSourceColor();
  return o;
}

std::vector<uint32_t> Visible(const Composition& c, int64_t outFrame) {
  OutputFrame f;
  EXPECT_TRUE(c.FrameAt(outFrame, &f).ok);
  auto s = c.SceneFor(f);
  EXPECT_TRUE(s.ok()) << s.status.errorMessage;
  std::vector<uint32_t> out;
  for (const Draw& d : s.value.draws) {
    if (d.source.kind == DrawKind::Image) {
      out.push_back(d.source.texture);
    }
  }
  return out;
}

}  // namespace

TEST(ComposeSceneBuilder, OverlaysFollowOutputTimeAcrossSeams) {
  Clip clip(Cfr(30));
  CompositionInput in = Input(clip, {{20 * kF, 25 * kF}, {0, 5 * kF}});
  // Starts exactly at the seam (output 5 frames) and ends two frames later.
  in.overlays.push_back(Overlay(5 * kF, 7 * kF, 0.25, 0.25, 0.5, 0.5, 1.0, 11));
  // Starts inside frame 7 (from its pts on), ends inside frame 8.
  in.overlays.push_back(Overlay(static_cast<int64_t>(7.5 * kF),
                                static_cast<int64_t>(8.5 * kF), 0, 0, 0.1, 0.1, 1.0, 12));
  const Composition c = Prepared(std::move(in));
  EXPECT_TRUE(Visible(c, 4).empty()) << "last frame of the first piece";
  EXPECT_EQ(Visible(c, 5), (std::vector<uint32_t>{11})) << "first frame after the seam";
  EXPECT_EQ(Visible(c, 6), (std::vector<uint32_t>{11}));
  EXPECT_TRUE(Visible(c, 7).empty()) << "toUs is exclusive; 7.5 > pts 7";
  EXPECT_EQ(Visible(c, 8), (std::vector<uint32_t>{12})) << "from <= pts < to";
  EXPECT_TRUE(Visible(c, 9).empty());
}

TEST(ComposeSceneBuilder, OverlayDrawsAreImagesOverTheVideoInSpecOrder) {
  Clip clip(Cfr(30), 400, 200);
  CompositionInput in = Input(clip, {{0, 10 * kF}});
  // Listed later = on top, whatever the start times.
  in.overlays.push_back(Overlay(2 * kF, 9 * kF, 0.25, 0.5, 0.5, 0.25, 0.6, 21));
  in.overlays.push_back(Overlay(0, 9 * kF, 0.0, 0.0, 1.0, 1.0, 1.0, 22));
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(Visible(c, 3), (std::vector<uint32_t>{21, 22}));
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(3, &f).ok);
  auto s = c.SceneFor(f);
  ASSERT_TRUE(s.ok());
  ASSERT_EQ(s.value.draws.size(), 3u);
  EXPECT_EQ(s.value.draws[0].source.kind, DrawKind::Video);
  EXPECT_LT(s.value.draws[0].z, s.value.draws[1].z);
  const Draw& o = s.value.draws[1];
  EXPECT_EQ(o.layer, 0);
  // x 0.25, y 0.5, w 0.5, h 0.25 of 400x200: 100..300 x 100..150, exact (the
  // GPU blends in RGB; the CPU path's even snap came from NV12 chroma pairs).
  EXPECT_DOUBLE_EQ(o.dst.cx, 200);
  EXPECT_DOUBLE_EQ(o.dst.cy, 125);
  EXPECT_DOUBLE_EQ(o.dst.width, 200);
  EXPECT_DOUBLE_EQ(ResolvedHeight(o.dst, o.srcRect), 50) << "stretched, not the image aspect";
  EXPECT_DOUBLE_EQ(o.dst.rotationDeg, 0);
  EXPECT_DOUBLE_EQ(o.srcRect.w, 8);
  EXPECT_DOUBLE_EQ(o.srcRect.h, 4);
  EXPECT_DOUBLE_EQ(o.opacity, 0.6);
  EXPECT_EQ(o.mask.shape, MaskShape::None);
  EXPECT_EQ(o.source.alpha, AlphaMode::Premultiplied);
  EXPECT_TRUE(o.colour.identity) << "sRGB image on SDR BT.709 output";
}

TEST(ComposeSceneBuilder, OverlayShowsOnABlank) {
  Clip clip(Cfr(30));
  CompositionInput in = Input(clip, {{10 * kF, 12 * kF}, ExportRange::Blank(4 * kF)});
  in.overlays.push_back(Overlay(2 * kF, 4 * kF, 0.25, 0.25, 0.5, 0.5, 1.0, 31));
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(Visible(c, 2), (std::vector<uint32_t>{31}));
  EXPECT_EQ(Visible(c, 3), (std::vector<uint32_t>{31}));
  EXPECT_TRUE(Visible(c, 4).empty());
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(2, &f).ok);
  EXPECT_TRUE(f.blank);
}

TEST(ComposeSceneBuilder, OverlayOnHdrOutputGetsTheBt2408Stage) {
  Clip clip(Cfr(10));
  clip.info.color.primaries = 9;
  clip.info.color.transfer = 16;
  clip.info.color.matrix = 9;
  CompositionInput in = Input(clip, {{0, 5 * kF}});
  in.output.primaries = 9;
  in.output.transfer = 16;
  in.output.matrix = 9;
  in.overlays.push_back(Overlay(0, 5 * kF, 0, 0, 1, 1, 1.0, 41));
  const Composition c = Prepared(std::move(in));
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  ASSERT_EQ(s.value.draws.size(), 2u);
  EXPECT_TRUE(s.value.draws[0].colour.identity) << "PQ video on PQ output";
  const ColorStageDesc& g = s.value.draws[1].colour;
  EXPECT_FALSE(g.identity);
  EXPECT_NEAR(EvaluateColorStage(g, {1, 1, 1})[0], PqInverseEotf(203.0), 1e-9);
}

// --- Time lookup ---------------------------------------------------------------------

TEST(ComposeSceneBuilder, FrameNearIsTheMidpointRuleOnOutputFrames) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(Input(clip, {{0, 10 * kF}}));
  OutputFrame f;
  for (int64_t k = 0; k < c.frameCount(); ++k) {
    ASSERT_TRUE(c.FrameNear(k * kF, &f).ok);
    EXPECT_EQ(f.index, k) << "a frame's own pts selects it";
  }
  ASSERT_TRUE(c.FrameNear(kF + kF / 2, &f).ok);
  EXPECT_EQ(f.index, 1) << "midpoint 49999.5 >= 49999";
  ASSERT_TRUE(c.FrameNear(kF + kF / 2 + 1, &f).ok);
  EXPECT_EQ(f.index, 2);
  ASSERT_TRUE(c.FrameNear(-500, &f).ok);
  EXPECT_EQ(f.index, 0);
  ASSERT_TRUE(c.FrameNear(c.durationUs() + 1000000, &f).ok);
  EXPECT_EQ(f.index, 9);
  EXPECT_FALSE(c.FrameAt(10, &f).ok);
  EXPECT_FALSE(c.FrameAt(-1, &f).ok);
}

TEST(ComposeSceneBuilder, SnappingIsIdempotent) {
  Clip clip(Cfr(30));
  const Composition c = Prepared(
      Input(clip, {{static_cast<int64_t>(2.4 * kF), static_cast<int64_t>(5.6 * kF)},
                   ExportRange::Blank(50000)}));
  CompositionInput again;
  again.main = clip.info;
  again.plan = c.plan();
  const Composition c2 = Prepared(std::move(again));
  EXPECT_EQ(SourceFrames(c2), SourceFrames(c));
  EXPECT_EQ(OutPts(c2), OutPts(c));
  EXPECT_EQ(c2.durationUs(), c.durationUs());
}

// --- Declared, not implemented yet -------------------------------------------------

TEST(ComposeSceneBuilder, LaterFeaturesAreRejectedUntilTheirPhase) {
  Clip clip(Cfr(10));
  auto rejects = [&](void (*mutate)(CompositionInput*)) {
    CompositionInput in = Input(clip, {{0, 5 * kF}});
    mutate(&in);
    auto c = Composition::Prepare(std::move(in));
    EXPECT_FALSE(c.ok());
    EXPECT_EQ(c.status.errorCode, kErrInvalidArgument);
  };
  rejects([](CompositionInput* in) { in->layers.push_back({}); });
  rejects([](CompositionInput* in) { in->sources.push_back({}); });
  rejects([](CompositionInput* in) { in->main.image = SourceRef{}; });
  rejects([](CompositionInput* in) { in->looks.resize(1); in->looks[0].sourceIndex = 1; });
  rejects([](CompositionInput* in) { in->texts.push_back({}); });
  rejects([](CompositionInput* in) { in->canvas.width = 1080; in->canvas.height = 1920; });
  rejects([](CompositionInput* in) { in->canvas.background = BackgroundKind::Blur; });
  rejects([](CompositionInput* in) { in->looks.resize(1); in->looks[0].fit = Fit::Contain; });
  rejects([](CompositionInput* in) { in->looks.resize(1); in->looks[0].crop = CropSpec{}; });
  rejects([](CompositionInput* in) { in->looks.resize(1); in->looks[0].colour.lut.enabled = true; });
  rejects([](CompositionInput* in) { in->looks.resize(2); });
  rejects([](CompositionInput* in) { in->main.timeline = nullptr; });
  rejects([](CompositionInput* in) { in->plan.pieces.clear(); });
  rejects([](CompositionInput* in) {
    OverlayInput o;
    o.spec.fromUs = 10;
    o.spec.toUs = 5;
    in->overlays.push_back(o);
  });
  // A look of defaults is today's export.
  CompositionInput ok = Input(clip, {{0, 5 * kF}});
  ok.looks.resize(1);
  EXPECT_TRUE(Composition::Prepare(std::move(ok)).ok());
}
