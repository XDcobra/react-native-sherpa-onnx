// E24 layers, E15 several videos, E16 still segments in the SceneBuilder: the
// box rule (fractions, height from the crop, a circle squares its crop, a
// straight rect on whole pixels), rotation on top of a rotated source, the
// layer frame rule at 24 / 30 / 60 fps, the drawing order (segment, layers by
// z, overlays, texts), segments of other sources and stills, the decoders a
// composition runs at once, and what is rejected.

#include <cmath>
#include <functional>
#include <vector>

#include <gtest/gtest.h>

#include "compose/SceneBuilder.h"
#include "fake_text_rasterizer.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using sherpa_onnx::video::compose::text::test::FakeTextRasterizer;

namespace {

constexpr int64_t kF = 33333;

std::vector<SampleEntry> Cfr(int frames, double fps, int64_t startUs = 0) {
  std::vector<SampleEntry> s(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    s[i].ptsUs = startUs + static_cast<int64_t>(std::llround(i * 1e6 / fps));
    s[i].dtsUs = s[i].ptsUs;
    s[i].flags = i % 10 == 0 ? kSampleKey : 0;
  }
  return s;
}

struct Clip {
  Timeline timeline;
  VideoSourceInfo info;
  Clip(int frames, double fps, int w, int h, int rotation = 0) {
    timeline.AssignImmutable(Cfr(frames, fps));
    info.timeline = &timeline;
    info.width = w;
    info.height = h;
    const bool q = rotation == 90 || rotation == 270;
    info.displayWidth = q ? h : w;
    info.displayHeight = q ? w : h;
    info.transform.rotationDegrees = rotation;
    info.nominalFps = {static_cast<int>(std::lround(fps)), 1};
  }
};

VideoSourceInfo Image(int w, int h, uint32_t texture = 7) {
  VideoSourceInfo s;
  s.width = w;
  s.height = h;
  s.displayWidth = w;
  s.displayHeight = h;
  SourceRef r;
  r.kind = DrawKind::Image;
  r.width = w;
  r.height = h;
  r.texture = texture;
  r.alpha = AlphaMode::Premultiplied;
  r.color = ImageSourceColor();
  s.image = r;
  return s;
}

PlanSourceBounds Bounds(const Clip& c) {
  return {c.timeline.startUs(), c.timeline.endUs(), false};
}

PlanSourceBounds ImageBounds() { return {0, 0, true}; }

CompositionInput Input(const Clip& main, std::vector<ExportRange> ranges,
                       std::vector<VideoSourceInfo> sources = {},
                       std::vector<PlanSourceBounds> bounds = {}) {
  CompositionInput in;
  in.main = main.info;
  in.sources = std::move(sources);
  bounds.insert(bounds.begin(), Bounds(main));
  const Status st = BuildCompositionPlan(ranges, bounds, &in.plan);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return in;
}

Composition Prepared(CompositionInput in) {
  auto c = Composition::Prepare(std::move(in));
  EXPECT_TRUE(c.ok()) << c.status.errorMessage;
  return c.value;
}

LayerInput Layer(int source, int64_t from, int64_t to) {
  LayerInput l;
  l.sourceIndex = source;
  l.fromUs = from;
  l.toUs = to;
  return l;
}

const Draw* LayerDrawOf(const Scene& s, int layer) {
  for (const Draw& d : s.draws) {
    if (d.tier == 1 && d.layer == layer) return &d;
  }
  return nullptr;
}

}  // namespace

// --- The box ----------------------------------------------------------------------

TEST(Layers, BoxFromFractionsHeightFollowsTheCrop) {
  Clip main(30, 30, 640, 360);
  Clip cam(30, 30, 320, 240);
  auto in = Input(main, {{0, 30 * kF}}, {cam.info}, {Bounds(cam)});
  LayerInput l = Layer(1, 0, 30 * kF);
  l.cx = 0.8;
  l.cy = 0.25;
  l.w = 0.3;
  l.rotationDeg = 15;
  l.crop = RectD{0.25, 0, 0.5, 1.0};  // 160 x 240 of the camera
  in.layers.push_back(l);
  const Composition c = Prepared(std::move(in));
  auto s = c.SceneAt(5 * kF);
  ASSERT_TRUE(s.ok());
  const Draw* d = LayerDrawOf(s.value, 0);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->source.kind, DrawKind::Video);
  EXPECT_EQ(d->source.sourceIndex, 1);
  EXPECT_DOUBLE_EQ(d->dst.cx, 0.8 * 640);
  EXPECT_DOUBLE_EQ(d->dst.cy, 0.25 * 360);
  EXPECT_DOUBLE_EQ(d->dst.width, 0.3 * 640);
  // 160 x 240 crop: the box is 1.5 times as tall as wide.
  EXPECT_DOUBLE_EQ(d->dst.height, 0.3 * 640 * 1.5);
  EXPECT_DOUBLE_EQ(d->dst.rotationDeg, 15);
  EXPECT_DOUBLE_EQ(d->srcRect.x, 80);
  EXPECT_DOUBLE_EQ(d->srcRect.w, 160);
  EXPECT_DOUBLE_EQ(d->srcRect.h, 240);
  EXPECT_EQ(d->mask.shape, MaskShape::Rect);
}

TEST(Layers, CircleSquaresTheCropAroundItsCentre) {
  Clip main(30, 30, 640, 360);
  Clip cam(30, 30, 320, 240);
  auto in = Input(main, {{0, 30 * kF}}, {cam.info}, {Bounds(cam)});
  LayerInput l = Layer(1, 0, 30 * kF);
  l.shape = LayerShape::Circle;
  l.w = 0.25;
  l.borderWidth = 0.01;
  l.borderColor = {1, 1, 1, 1};
  in.layers.push_back(l);
  const Composition c = Prepared(std::move(in));
  const Draw* d = nullptr;
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  d = LayerDrawOf(s.value, 0);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->mask.shape, MaskShape::Circle);
  EXPECT_DOUBLE_EQ(d->srcRect.w, 240);
  EXPECT_DOUBLE_EQ(d->srcRect.h, 240);
  EXPECT_DOUBLE_EQ(d->srcRect.x, 40);
  EXPECT_DOUBLE_EQ(d->dst.width, d->dst.height);
  // The border scales with the frame's shorter side (a still at maxSide looks the same).
  EXPECT_DOUBLE_EQ(d->border.width, 0.01 * 360);
  EXPECT_GT(d->border.color.a, 0.99);
}

TEST(Layers, StraightRectsSitOnWholePixelsSoTilesMeet) {
  Clip main(30, 30, 640, 360);
  Clip a(30, 30, 640, 360);
  Clip b(30, 30, 640, 360);
  auto in = Input(main, {{0, 30 * kF}}, {a.info, b.info}, {Bounds(a), Bounds(b)});
  // Side by side with odd fractions: the right edge of one is the left edge of the other.
  LayerInput left = Layer(1, 0, 30 * kF);
  left.cx = 0.25;
  left.w = 0.5003;
  LayerInput right = Layer(2, 0, 30 * kF);
  right.cx = 0.75;
  right.w = 0.4997;
  in.layers = {left, right};
  const Composition c = Prepared(std::move(in));
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  const Draw* l = LayerDrawOf(s.value, 0);
  const Draw* r = LayerDrawOf(s.value, 1);
  ASSERT_TRUE(l && r);
  auto edges = [](const Draw& d, double* x0, double* x1) {
    *x0 = d.dst.cx - d.dst.width / 2;
    *x1 = d.dst.cx + d.dst.width / 2;
  };
  double l0, l1, r0, r1;
  edges(*l, &l0, &l1);
  edges(*r, &r0, &r1);
  EXPECT_DOUBLE_EQ(l0, std::round(l0));
  EXPECT_DOUBLE_EQ(l1, std::round(l1));
  EXPECT_DOUBLE_EQ(r0, std::round(r0));
  EXPECT_DOUBLE_EQ(l1, r0) << "no seam, no overlap";
  EXPECT_DOUBLE_EQ(r1, 640);
  EXPECT_DOUBLE_EQ(l->dst.cy - l->dst.height / 2, std::round(l->dst.cy - l->dst.height / 2));
}

TEST(Layers, RotationAddsToARotatedSource) {
  Clip main(30, 30, 640, 360);
  Clip phone(30, 30, 320, 180, 90);  // a portrait phone clip, coded landscape
  auto in = Input(main, {{0, 30 * kF}}, {phone.info}, {Bounds(phone)});
  LayerInput l = Layer(1, 0, 30 * kF);
  l.w = 0.2;
  l.rotationDeg = 10;
  l.shape = LayerShape::Round;
  l.cornerRadius = 0.2;
  in.layers.push_back(l);
  const Composition c = Prepared(std::move(in));
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok());
  const Draw* d = LayerDrawOf(s.value, 0);
  ASSERT_NE(d, nullptr);
  EXPECT_DOUBLE_EQ(d->dst.rotationDeg, 90 + 10);
  // Upright the box is 0.2 * 640 wide and 16:9 portrait tall; in coded orientation swapped.
  const double bw = 0.2 * 640;
  const double bh = bw * 320.0 / 180.0;
  EXPECT_NEAR(d->dst.width, bh, 1e-9);
  EXPECT_NEAR(d->dst.height, bw, 1e-9);
  EXPECT_EQ(d->mask.shape, MaskShape::Rounded);
  EXPECT_NEAR(d->mask.cornerRadius, 0.2 * bw, 1e-9);
}

TEST(Layers, LengthsAreFractionsSoAStillAtMaxSideMatches) {
  Clip main(30, 30, 1280, 720);
  Clip cam(30, 30, 640, 360);
  auto make = [&](int maxSide) {
    auto in = Input(main, {{0, 30 * kF}}, {cam.info}, {Bounds(cam)});
    LayerInput l = Layer(1, 0, 30 * kF);
    l.shape = LayerShape::Round;
    l.cornerRadius = 0.25;
    l.borderWidth = 0.02;
    l.w = 0.4;
    in.layers.push_back(l);
    in.maxSide = maxSide;
    return Prepared(std::move(in));
  };
  const Composition big = make(0);
  const Composition small = make(320);
  auto sb = big.SceneAt(0);
  auto ss = small.SceneAt(0);
  ASSERT_TRUE(sb.ok() && ss.ok());
  const Draw* b = LayerDrawOf(sb.value, 0);
  const Draw* s = LayerDrawOf(ss.value, 0);
  const double k = 320.0 / 1280.0;
  EXPECT_NEAR(s->dst.width, b->dst.width * k, 1.0);
  EXPECT_NEAR(s->mask.cornerRadius, b->mask.cornerRadius * k, 0.5);
  EXPECT_NEAR(s->border.width, b->border.width * k, 1e-9);
}

// --- Time -----------------------------------------------------------------------

TEST(Layers, VisibleFromFromUntilBeforeTo) {
  Clip main(60, 30, 640, 360);
  Clip cam(60, 30, 320, 240);
  auto in = Input(main, {{0, 60 * kF}}, {cam.info}, {Bounds(cam)});
  in.layers.push_back(Layer(1, 10 * kF, 20 * kF));
  const Composition c = Prepared(std::move(in));
  for (int k = 0; k < 60; ++k) {
    OutputFrame f;
    ASSERT_TRUE(c.FrameAt(k, &f).ok);
    auto s = c.SceneFor(f);
    ASSERT_TRUE(s.ok());
    const bool visible = LayerDrawOf(s.value, 0) != nullptr;
    EXPECT_EQ(visible, k >= 10 && k < 20) << "frame " << k;
  }
  int64_t first = 0;
  int64_t past = 0;
  c.SourceSpan(1, &first, &past);
  EXPECT_EQ(first, 10);
  EXPECT_EQ(past, 20);
}

TEST(Layers, FrameRuleAt24And60FpsOverA30FpsOutput) {
  Clip main(90, 30, 640, 360);
  Clip film(80, 24, 320, 240);
  Clip fast(200, 60, 320, 240);
  auto in = Input(main, {{0, 90 * kF}}, {film.info, fast.info}, {Bounds(film), Bounds(fast)});
  LayerInput a = Layer(1, 0, 90 * kF);
  a.sourceInUs = 500000;  // starts half a second into the film
  LayerInput b = Layer(2, 0, 90 * kF);
  in.layers = {a, b};
  const Composition c = Prepared(std::move(in));
  for (int k = 0; k < 90; ++k) {
    OutputFrame f;
    ASSERT_TRUE(c.FrameAt(k, &f).ok);
    std::vector<SourceFrame> frames;
    c.VideoFramesFor(f, &frames);
    ASSERT_EQ(frames.size(), 3u);
    EXPECT_EQ(frames[0].source, 0);
    EXPECT_EQ(frames[0].frame, k);
    // The source frame nearest to the source time (the first whose midpoint is at or after it).
    const double tFilm = 0.5 + f.outPtsUs / 1e6;
    int64_t want = static_cast<int64_t>(std::ceil(tFilm * 24 - 0.5 - 1e-9));
    want = std::clamp<int64_t>(want, 0, 79);
    EXPECT_EQ(frames[1].frame, want) << "24 fps at output frame " << k;
    const double tFast = f.outPtsUs / 1e6;
    EXPECT_EQ(frames[2].frame, static_cast<int64_t>(std::ceil(tFast * 60 - 0.5 - 1e-9)))
        << "60 fps at output frame " << k;
  }
}

TEST(Layers, PastTheSourceEndTheLastFrameStays) {
  Clip main(60, 30, 640, 360);
  Clip cam(10, 30, 320, 240);
  auto in = Input(main, {{0, 60 * kF}}, {cam.info}, {Bounds(cam)});
  in.layers.push_back(Layer(1, 0, 60 * kF));
  const Composition c = Prepared(std::move(in));
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(40, &f).ok);
  std::vector<SourceFrame> frames;
  c.VideoFramesFor(f, &frames);
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[1].frame, 9);
}

// --- Order ----------------------------------------------------------------------

TEST(Layers, OrderIsSegmentLayersByZOverlaysThenTexts) {
  Clip main(30, 30, 640, 360);
  Clip a(30, 30, 320, 240);
  Clip b(30, 30, 320, 240);
  auto in = Input(main, {{0, 30 * kF}}, {a.info, b.info, Image(40, 30)},
                  {Bounds(a), Bounds(b), ImageBounds()});
  LayerInput top = Layer(1, 0, 30 * kF);
  top.z = 5;
  LayerInput low = Layer(2, 0, 30 * kF);
  low.z = -3;
  LayerInput img = Layer(3, 0, 30 * kF);
  img.z = 5;  // same z as `top`: list order
  img.opacity = 0.5;
  in.layers = {top, low, img};
  OverlayInput o;
  o.spec.fromUs = 0;
  o.spec.toUs = 30 * kF;
  o.spec.x = 0;
  o.spec.y = 0;
  o.spec.w = 0.2;
  o.spec.h = 0.2;
  o.image.kind = DrawKind::Image;
  o.image.width = 10;
  o.image.height = 10;
  o.image.texture = 9;
  o.image.color = ImageSourceColor();
  in.overlays.push_back(o);
  FakeTextRasterizer raster;
  text::TextSpec t;
  t.text16 = u"caption";
  t.fromUs = 0;
  t.toUs = 30 * kF;
  in.texts.push_back(t);
  in.textRasterizer = &raster;
  const Composition c = Prepared(std::move(in));
  auto s = c.SceneAt(0);
  ASSERT_TRUE(s.ok()) << s.status.errorMessage;
  std::vector<std::pair<int, int>> order;
  for (const Draw& d : s.value.draws) order.push_back({d.tier, d.layer});
  ASSERT_GE(order.size(), 6u);
  EXPECT_EQ(order[0], (std::pair<int, int>{0, -1})) << "the segment's picture first";
  EXPECT_EQ(order[1], (std::pair<int, int>{1, 1})) << "z -3";
  EXPECT_EQ(order[2], (std::pair<int, int>{1, 0})) << "z 5, listed first";
  EXPECT_EQ(order[3], (std::pair<int, int>{1, 2})) << "z 5, listed later";
  EXPECT_EQ(order[4].first, 2) << "the overlay above the layers";
  for (size_t i = 5; i < order.size(); ++i) EXPECT_EQ(order[i].first, 3) << "texts above all";
  const Draw* imgDraw = LayerDrawOf(s.value, 2);
  ASSERT_NE(imgDraw, nullptr);
  EXPECT_EQ(imgDraw->source.kind, DrawKind::Image);
  EXPECT_EQ(imgDraw->source.texture, 7u);
  EXPECT_DOUBLE_EQ(imgDraw->opacity, 0.5);
}

// --- Segments of other sources, stills ----------------------------------------------

TEST(Layers, TwoVideosOneAfterAnother) {
  Clip main(30, 30, 640, 360);
  Clip other(45, 25, 320, 240);
  auto in = Input(main, {{0, 30 * kF}, ExportRange::Of(1, 0, 1000000)}, {other.info},
                  {Bounds(other)});
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(c.frameCount(), 30 + 25);
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(30, &f).ok);
  EXPECT_EQ(f.source, 1);
  EXPECT_EQ(f.sourceFrame, 0);
  EXPECT_EQ(f.outPtsUs, c.plan().pieces[1].outStartUs);
  EXPECT_NEAR(static_cast<double>(f.outPtsUs), 1e6, 2.0);
  ASSERT_TRUE(c.FrameAt(54, &f).ok);
  EXPECT_EQ(f.sourceFrame, 24);
  auto s = c.SceneFor(f);
  ASSERT_TRUE(s.ok());
  ASSERT_EQ(s.value.draws.size(), 1u);
  EXPECT_EQ(s.value.draws[0].source.sourceIndex, 1);
  // 320 x 240 into the 640 x 360 canvas: fills it (cover) by default.
  EXPECT_DOUBLE_EQ(s.value.draws[0].srcRect.h, 180);
  // The seek rule on the second source's own timeline.
  ASSERT_TRUE(c.FrameNear(30 * kF + 400000, &f).ok);
  EXPECT_EQ(f.source, 1);
  EXPECT_EQ(f.sourceFrame, 10);
  EXPECT_EQ(c.PeakVideoSources(), 1) << "one after another: one decoder at a time";
  EXPECT_EQ(c.PeakVideoSources(10), 2) << "opened ten frames ahead, they overlap";
}

TEST(Layers, StillSegmentIsTimedLikeABlankAndDrawsItsImage) {
  Clip main(30, 30, 640, 360);
  auto in = Input(main, {ExportRange::Still(1, 1000000), {0, 10 * kF}}, {Image(400, 300)},
                  {ImageBounds()});
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(c.frameCount(), 30 + 10);
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(5, &f).ok);
  EXPECT_TRUE(f.blank) << "nothing to decode";
  EXPECT_EQ(f.source, 1);
  std::vector<SourceFrame> frames;
  c.VideoFramesFor(f, &frames);
  EXPECT_TRUE(frames.empty());
  auto s = c.SceneFor(f);
  ASSERT_TRUE(s.ok());
  EXPECT_FALSE(s.value.blank);
  ASSERT_EQ(s.value.draws.size(), 1u);
  EXPECT_EQ(s.value.draws[0].source.kind, DrawKind::Image);
  EXPECT_EQ(s.value.draws[0].source.texture, 7u);
  // 4:3 image filling 16:9: the window is the full width, cropped in height.
  EXPECT_DOUBLE_EQ(s.value.draws[0].srcRect.w, 400);
  EXPECT_DOUBLE_EQ(s.value.draws[0].srcRect.h, 225);
  EXPECT_FALSE(c.UsesVideo(1));
  EXPECT_EQ(c.PeakVideoSources(), 1);
}

TEST(Layers, PeakCountsVideosShownTogether) {
  Clip main(90, 30, 640, 360);
  Clip a(90, 30, 320, 240);
  Clip b(90, 30, 320, 240);
  Clip d(90, 30, 320, 240);
  auto in = Input(main, {{0, 90 * kF}}, {a.info, b.info, d.info, Image(8, 8)},
                  {Bounds(a), Bounds(b), Bounds(d), ImageBounds()});
  in.layers = {Layer(1, 0, 30 * kF), Layer(2, 20 * kF, 50 * kF), Layer(3, 60 * kF, 90 * kF),
               Layer(4, 0, 90 * kF)};
  const Composition c = Prepared(std::move(in));
  EXPECT_EQ(c.PeakVideoSources(), 3) << "the clip, a and b at frames 20..29";
  EXPECT_TRUE(c.UsesVideo(0));
  EXPECT_FALSE(c.UsesVideo(4)) << "an image needs no decoder";
}

TEST(Layers, ALayerOfOpacityZeroOpensNoDecoder) {
  Clip main(90, 30, 640, 360);
  Clip a(90, 30, 320, 240);
  Clip b(90, 30, 320, 240);
  auto in = Input(main, {{0, 90 * kF}}, {a.info, b.info}, {Bounds(a), Bounds(b)});
  in.layers = {Layer(1, 0, 90 * kF), Layer(2, 0, 90 * kF)};
  in.layers[0].opacity = 0;
  const Composition c = Prepared(std::move(in));
  EXPECT_FALSE(c.UsesVideo(1)) << "invisible: nothing to decode";
  EXPECT_TRUE(c.UsesVideo(2));
  EXPECT_EQ(c.PeakVideoSources(), 2) << "the clip and the visible layer";
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(10, &f).ok);
  std::vector<SourceFrame> frames;
  c.VideoFramesFor(f, &frames);
  EXPECT_EQ(frames.size(), 2u);
  for (const SourceFrame& sf : frames) EXPECT_NE(sf.source, 1);
}

TEST(Layers, PlanWithoutTheClipDoesNotUseIt) {
  Clip main(30, 30, 640, 360);
  Clip a(30, 30, 320, 240);
  auto in = Input(main, {ExportRange::Blank(1000000)}, {a.info}, {Bounds(a)});
  in.layers.push_back(Layer(1, 0, 1000000));
  const Composition c = Prepared(std::move(in));
  EXPECT_FALSE(c.UsesVideo(0));
  EXPECT_TRUE(c.UsesVideo(1));
  EXPECT_EQ(c.PeakVideoSources(), 1);
}

// --- Plans and rejections ------------------------------------------------------------

TEST(Layers, PlanClampsEachRangeToItsOwnSource) {
  ExportPlan plan;
  std::vector<PlanSourceBounds> b = {{0, 2000000, false}, {0, 500000, false}, {0, 0, true}};
  ASSERT_TRUE(BuildCompositionPlan({{0, 3000000}, ExportRange::Of(1, 100000, 900000),
                                    ExportRange::Still(2, 250000)},
                                   b, &plan)
                  .ok);
  ASSERT_EQ(plan.pieces.size(), 3u);
  EXPECT_EQ(plan.pieces[0].srcToUs, 2000000);
  EXPECT_EQ(plan.pieces[1].srcToUs, 500000);
  EXPECT_EQ(plan.pieces[1].source, 1);
  EXPECT_TRUE(plan.pieces[2].still());
  EXPECT_TRUE(plan.usesSource(1));
  EXPECT_FALSE(plan.usesSource(2));
  EXPECT_FALSE(BuildCompositionPlan({ExportRange::Of(2, 0, 100)}, b, &plan).ok) << "range of an image";
  EXPECT_FALSE(BuildCompositionPlan({ExportRange::Still(1, 100)}, b, &plan).ok) << "still of a video";
  EXPECT_FALSE(BuildCompositionPlan({ExportRange::Of(3, 0, 100)}, b, &plan).ok) << "no source 3";
}

TEST(Layers, OneVideoSourceShownTwiceAtOnceIsRejected) {
  Clip main(30, 30, 640, 360);
  Clip a(30, 30, 320, 240);
  auto in = Input(main, {{0, 30 * kF}}, {a.info}, {Bounds(a)});
  in.layers = {Layer(1, 0, 20 * kF), Layer(1, 10 * kF, 30 * kF)};
  auto c = Composition::Prepare(in);
  ASSERT_FALSE(c.ok());
  EXPECT_NE(c.status.errorMessage.find("shown twice"), std::string::npos) << c.status.errorMessage;
  // One after another is fine.
  in.layers = {Layer(1, 0, 10 * kF), Layer(1, 10 * kF, 30 * kF)};
  EXPECT_TRUE(Composition::Prepare(in).ok());
}

TEST(Layers, InvalidLayersAreRejectedWithTheField) {
  Clip main(30, 30, 640, 360);
  Clip a(30, 30, 320, 240);
  auto base = Input(main, {{0, 30 * kF}}, {a.info}, {Bounds(a)});
  struct Case {
    const char* name;
    std::function<void(LayerInput*)> edit;
    const char* field;
  };
  const std::vector<Case> cases = {
      {"source", [](LayerInput* l) { l->sourceIndex = 2; }, "source 2"},
      {"times", [](LayerInput* l) { l->toUs = l->fromUs; }, "fromUs"},
      {"width", [](LayerInput* l) { l->w = 0; }, "box w"},
      {"sourceRect", [](LayerInput* l) { l->crop = RectD{0.5, 0, 0.6, 1}; }, "sourceRect"},
      {"radius", [](LayerInput* l) { l->cornerRadius = 0.7; }, "cornerRadius"},
      {"border", [](LayerInput* l) { l->borderWidth = -1; }, "border"},
      {"opacity", [](LayerInput* l) { l->opacity = 1.5; }, "opacity"},
      {"nan", [](LayerInput* l) { l->cx = NAN; }, "finite"},
  };
  for (const Case& k : cases) {
    CompositionInput in = base;
    LayerInput l = Layer(1, 0, 30 * kF);
    k.edit(&l);
    in.layers.push_back(l);
    auto c = Composition::Prepare(std::move(in));
    ASSERT_FALSE(c.ok()) << k.name;
    EXPECT_EQ(c.status.errorCode, kErrInvalidArgument) << k.name;
    EXPECT_NE(c.status.errorMessage.find(k.field), std::string::npos)
        << k.name << ": " << c.status.errorMessage;
  }
}
