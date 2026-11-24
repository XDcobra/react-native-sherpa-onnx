// The CPU reference of the shaders (what G2's GPU golden tests compare
// against): chroma siting in yuv_to_rgb and to_output, the draw blend
// (premultiplied alpha, unpremultiply before the colour stage, mask shapes
// with anti-aliasing, border, opacity), and the scene geometry of rotated and
// mirrored clips against today's libyuv rotation, pixel for pixel.

#include "reference_renderer.h"

#include "compose/SceneBuilder.h"
#include "core/ColorConvert.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::reference;

namespace {

YuvPlaneFormat Fmt709(ColorRange range = ColorRange::Limited) {
  YuvPlaneFormat f;
  f.matrix = h273::kMatrixBt709;
  f.range = range;
  return f;
}

Image Solid(int w, int h, const Vec4& c) {
  Image img(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      img.Set(x, y, c);
    }
  }
  return img;
}

Draw BoxDraw(double cx, double cy, double w, double h, int srcW = 4, int srcH = 4) {
  Draw d;
  d.source.kind = DrawKind::Image;
  d.source.alpha = AlphaMode::Premultiplied;
  d.source.width = srcW;
  d.source.height = srcH;
  d.srcRect = {0, 0, static_cast<double>(srcW), static_cast<double>(srcH)};
  d.dst.cx = cx;
  d.dst.cy = cy;
  d.dst.width = w;
  d.dst.height = h;
  return d;
}

}  // namespace

// --- yuv_to_rgb / to_output -----------------------------------------------------

TEST(ComposeReference, LeftSitedChromaWeights) {
  // One chroma row 0.2, 0.8, 0.5 (Cb), 0.3, 0.3, 0.3 (Cr) under 6 luma columns.
  Planes p(6, 2);
  const double cb[] = {0.2, 0.8, 0.5};
  for (int j = 0; j < 3; ++j) {
    p.uv[j * 2] = cb[j];
    p.uv[j * 2 + 1] = 0.3;
  }
  const auto left = ChromaOffsetTexels(ChromaSiting::Left);
  // Even columns are co-sited with a chroma sample: weight 1.
  EXPECT_NEAR(SampleChroma(p, 0, 0, left)[0], 0.2, 1e-12);
  EXPECT_NEAR(SampleChroma(p, 2, 0, left)[0], 0.8, 1e-12);
  EXPECT_NEAR(SampleChroma(p, 4, 1, left)[0], 0.5, 1e-12);
  // Odd columns sit halfway between two samples: 50 / 50.
  EXPECT_NEAR(SampleChroma(p, 1, 0, left)[0], 0.5, 1e-12);
  EXPECT_NEAR(SampleChroma(p, 3, 0, left)[0], 0.65, 1e-12);
  EXPECT_NEAR(SampleChroma(p, 5, 0, left)[0], 0.5, 1e-12) << "clamped at the edge";
  // Centre siting (JPEG): sample j sits between columns 2j and 2j + 1, so
  // column 2 is 1.5 columns from sample 0 and 0.5 from sample 1.
  const auto centre = ChromaOffsetTexels(ChromaSiting::Center);
  EXPECT_NEAR(SampleChroma(p, 0, 0, centre)[0], 0.2, 1e-12) << "clamped";
  EXPECT_NEAR(SampleChroma(p, 2, 0, centre)[0], 0.25 * 0.2 + 0.75 * 0.8, 1e-12);
  // The full input stage uses those chroma values.
  YuvToRgbParams params;
  ASSERT_TRUE(MakeYuvToRgb(Fmt709(), &params));
  p.y.assign(p.y.size(), 0.5);
  const Image rgb = YuvToRgb(p, params);
  const Vec3 want = EvaluateYuvToRgb(params, {0.5, 0.5, 0.3});
  const Vec4 got = rgb.Get(1, 0);
  for (int c = 0; c < 3; ++c) {
    EXPECT_NEAR(got[c], want[c], 1e-12);
  }
  EXPECT_DOUBLE_EQ(got[3], 1.0);
}

TEST(ComposeReference, ToOutputSitesChromaOnTheEvenColumns) {
  // Columns: red, blue, blue, blue (two rows). Left siting: chroma 0 is
  // [1 2 1] / 4 around column 0 = 0.75 red + 0.25 blue (column -1 clamps).
  Image canvas(4, 2);
  for (int y = 0; y < 2; ++y) {
    canvas.Set(0, y, {1, 0, 0, 1});
    for (int x = 1; x < 4; ++x) {
      canvas.Set(x, y, {0, 0, 1, 1});
    }
  }
  RgbToYuvParams p;
  ASSERT_TRUE(MakeRgbToYuv(Fmt709(), &p));
  const Planes out = ToOutput(canvas, p);
  const Vec3 want0 = EvaluateRgbToYuv(p, {0.75, 0, 0.25});
  const Vec3 want1 = EvaluateRgbToYuv(p, {0, 0, 1});
  EXPECT_NEAR(out.uv[0], want0[1], 1e-12);
  EXPECT_NEAR(out.uv[1], want0[2], 1e-12);
  EXPECT_NEAR(out.uv[2], want1[1], 1e-12) << "chroma 1 at column 2: all blue";
  EXPECT_NEAR(out.y[0], EvaluateRgbToYuv(p, {1, 0, 0})[0], 1e-12);
  // RP 219 red in 8-bit codes.
  EXPECT_EQ(Quantize({out.y[0]}, 255)[0], 63);
}

TEST(ComposeReference, YuvRoundTripKeepsFlatAreasExact) {
  for (ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
    // 8x4 NV12 of two flat, in-gamut halves (left / right of column 4).
    RgbToYuvParams enc;
    ASSERT_TRUE(MakeRgbToYuv(Fmt709(range), &enc));
    const Vec3 left = EvaluateRgbToYuv(enc, {0.6, 0.3, 0.2});
    const Vec3 right = EvaluateRgbToYuv(enc, {0.1, 0.5, 0.7});
    auto q = [](double v) { return std::lround(v * 255.0) / 255.0; };
    Planes in(8, 4);
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 8; ++x) {
        in.y[y * 8 + x] = q(x < 4 ? left[0] : right[0]);
      }
    }
    for (int k = 0; k < 2; ++k) {
      for (int j = 0; j < 4; ++j) {
        in.uv[(k * 4 + j) * 2] = q(j < 2 ? left[1] : right[1]);
        in.uv[(k * 4 + j) * 2 + 1] = q(j < 2 ? left[2] : right[2]);
      }
    }
    YuvToRgbParams toRgb;
    RgbToYuvParams toYuv;
    ASSERT_TRUE(MakeYuvToRgb(Fmt709(range), &toRgb));
    ASSERT_TRUE(MakeRgbToYuv(Fmt709(range), &toYuv));
    const Planes out = ToOutput(YuvToRgb(in, toRgb), toYuv);
    const auto qy = Quantize(out.y, 255);
    const auto quv = Quantize(out.uv, 255);
    for (int y = 0; y < 4; ++y) {
      for (int x : {0, 1, 6, 7}) {
        EXPECT_EQ(qy[y * 8 + x], std::lround((x < 4 ? left : right)[0] * 255.0))
            << x << "," << y;
      }
    }
    // Chroma texels 0 and 3 lie inside the flat halves.
    EXPECT_EQ(quv[0], std::lround(left[1] * 255.0));
    EXPECT_EQ(quv[1], std::lround(left[2] * 255.0));
    EXPECT_EQ(quv[6], std::lround(right[1] * 255.0));
    EXPECT_EQ(quv[7], std::lround(right[2] * 255.0));
  }
}

// --- draw blend -------------------------------------------------------------------

TEST(ComposeReference, PremultipliedSourceOver) {
  Image canvas(4, 4);
  Clear(&canvas, {0.2, 0.4, 0.6, 1});
  // Straight (1, 0, 0) at alpha 0.5, premultiplied in the texture.
  const Image src = Solid(4, 4, {0.5, 0, 0, 0.5});
  Draw d = BoxDraw(2, 2, 4, 4);
  d.opacity = 0.5;
  DrawOne(&canvas, d, src);
  const Vec4 got = canvas.Get(1, 1);
  // src * 0.25 + (1 - 0.25) * dst
  EXPECT_NEAR(got[0], 0.25 + 0.75 * 0.2, 1e-12);
  EXPECT_NEAR(got[1], 0.75 * 0.4, 1e-12);
  EXPECT_NEAR(got[2], 0.75 * 0.6, 1e-12);
  EXPECT_NEAR(got[3], 1.0, 1e-12);
}

TEST(ComposeReference, ColourStageRunsOnUnpremultipliedColour) {
  // A half-transparent mid-grey graphic on PQ output: the stage must see the
  // straight grey 0.5, not the premultiplied 0.25.
  OutputColor pq;
  pq.primaries = 9;
  pq.transfer = 16;
  pq.bitDepth = 10;
  Draw d = BoxDraw(2, 2, 4, 4);
  ASSERT_TRUE(BuildColorStage(ImageSourceColor(), pq, {}, &d.colour).ok);
  Image canvas(4, 4);
  Clear(&canvas, {0, 0, 0, 1});
  DrawOne(&canvas, d, Solid(4, 4, {0.25, 0.25, 0.25, 0.5}));
  const double right = EvaluateColorStage(d.colour, {0.5, 0.5, 0.5})[0] * 0.5;
  const double wrong = EvaluateColorStage(d.colour, {0.25, 0.25, 0.25})[0];
  EXPECT_NEAR(canvas.Get(2, 2)[0], right, 1e-12);
  EXPECT_GT(std::fabs(right - wrong), 0.05);
}

TEST(ComposeReference, MaskShapesAndAntiAliasing) {
  // White 10x10 box centred at (8.5, 8): x from 3.5 to 13.5, so columns 3 and
  // 13 have their centres exactly on the edge.
  const Image white = Solid(4, 4, {1, 1, 1, 1});
  auto render = [&](MaskShape shape, double radius) {
    Image canvas(17, 16);
    Clear(&canvas, {0, 0, 0, 1});
    Draw d = BoxDraw(8.5, 8, 10, 10);
    d.mask.shape = shape;
    d.mask.cornerRadius = radius;
    DrawOne(&canvas, d, white);
    return canvas;
  };
  const Image rect = render(MaskShape::Rect, 0);
  EXPECT_NEAR(rect.Get(8, 8)[0], 1.0, 1e-12);
  EXPECT_NEAR(rect.Get(3, 8)[0], 0.5, 1e-12) << "edge through the pixel centre";
  EXPECT_NEAR(rect.Get(13, 8)[0], 0.5, 1e-12);
  EXPECT_NEAR(rect.Get(2, 8)[0], 0.0, 1e-12);
  EXPECT_NEAR(rect.Get(4, 3)[0], 1.0, 1e-12) << "top edge at y = 3 is a pixel border";
  // None: the same box with hard edges (no half-covered pixels).
  const Image none = render(MaskShape::None, 0);
  EXPECT_NEAR(none.Get(3, 8)[0], 1.0, 1e-12) << "half-open box: the left edge is in";
  EXPECT_NEAR(none.Get(13, 8)[0], 0.0, 1e-12) << "the right edge is out";
  // Circle (radius 5): the box corner is outside, the middle of a side inside.
  const Image circle = render(MaskShape::Circle, 0);
  EXPECT_NEAR(circle.Get(4, 3)[0], 0.0, 1e-12);
  EXPECT_NEAR(circle.Get(8, 4)[0], 1.0, 1e-12);
  EXPECT_NEAR(circle.Get(8, 8)[0], 1.0, 1e-12);
  // Off the axes the edge is the circle: pixel (5, 4) centre (5.5, 4.5) is
  // 4.61 from the centre (8.5, 8), so 0.39 inside: coverage 0.89.
  const double dist = std::hypot(8.5 - 5.5, 8.0 - 4.5) - 5.0;
  EXPECT_NEAR(circle.Get(5, 4)[0], std::clamp(0.5 - dist, 0.0, 1.0), 1e-12);
  EXPECT_GT(circle.Get(5, 4)[0], 0.8);
  EXPECT_LT(circle.Get(5, 4)[0], 0.95);
  // Rounded radius 3: the very corner pixel is cut, one in is kept.
  const Image rounded = render(MaskShape::Rounded, 3);
  EXPECT_NEAR(rounded.Get(3, 3)[0], 0.0, 1e-12);
  EXPECT_NEAR(rounded.Get(5, 4)[0], 1.0, 1e-12);
  EXPECT_NEAR(rect.Get(4, 3)[0], 1.0, 1e-12) << "while the rect keeps its corner";
}

TEST(ComposeReference, BorderIsABandInsideTheEdge) {
  Image canvas(16, 16);
  Clear(&canvas, {0, 0, 0, 1});
  Draw d = BoxDraw(8, 8, 12, 12);  // 2 .. 14
  d.mask.shape = MaskShape::Rect;
  d.border.width = 2;
  d.border.color = {1, 0, 0, 1};
  DrawOne(&canvas, d, Solid(4, 4, {0, 0, 1, 1}));
  // Column 2 (0.5 inside) and 3 (1.5 inside): red; column 4 (2.5): blue.
  EXPECT_NEAR(canvas.Get(2, 8)[0], 1.0, 1e-12);
  EXPECT_NEAR(canvas.Get(3, 8)[0], 1.0, 1e-12);
  EXPECT_NEAR(canvas.Get(4, 8)[0], 0.0, 1e-12);
  EXPECT_NEAR(canvas.Get(4, 8)[2], 1.0, 1e-12);
  EXPECT_NEAR(canvas.Get(8, 8)[2], 1.0, 1e-12);
  // A half-transparent border mixes with the content.
  Image c2(16, 16);
  Clear(&c2, {0, 0, 0, 1});
  d.border.color = {1, 0, 0, 0.5};
  DrawOne(&c2, d, Solid(4, 4, {0, 0, 1, 1}));
  EXPECT_NEAR(c2.Get(2, 8)[0], 0.5, 1e-12);
  EXPECT_NEAR(c2.Get(2, 8)[2], 0.5, 1e-12);
}

TEST(ComposeReference, OpacityAndDrawOrder) {
  Scene s;
  s.canvas.width = 4;
  s.canvas.height = 4;
  s.canvas.background.color = {0, 0, 0, 1};
  Draw a = BoxDraw(2, 2, 4, 4);
  a.layer = 0;
  Draw b = BoxDraw(2, 2, 4, 4);
  b.layer = 1;
  b.opacity = 0.5;
  s.draws = {a, b};
  const Image red = Solid(4, 4, {1, 0, 0, 1});
  const Image green = Solid(4, 4, {0, 1, 0, 1});
  Image canvas;
  ASSERT_TRUE(Render(
      s, [&](const Draw& d) { return d.layer == 0 ? &red : &green; }, &canvas));
  const Vec4 px = canvas.Get(0, 0);
  EXPECT_NEAR(px[0], 0.5, 1e-12);
  EXPECT_NEAR(px[1], 0.5, 1e-12);
  EXPECT_NEAR(px[3], 1.0, 1e-12);
}

TEST(ComposeReference, ScaledDrawSamplesBilinearAtPixelCentres) {
  // A 2x1 black / white image stretched over 4x1: columns sample at u =
  // 0.25, 0.75, 1.25, 1.75 -> 0, 0.25, 0.75, 1 (clamped at the ends).
  Image src(2, 1);
  src.Set(0, 0, {0, 0, 0, 1});
  src.Set(1, 0, {1, 1, 1, 1});
  Image canvas(4, 1);
  Clear(&canvas, {0, 0, 0, 1});
  Draw d = BoxDraw(2, 0.5, 4, 1, 2, 1);
  d.source.alpha = AlphaMode::Opaque;
  DrawOne(&canvas, d, src);
  EXPECT_NEAR(canvas.Get(0, 0)[0], 0.0, 1e-12);
  EXPECT_NEAR(canvas.Get(1, 0)[0], 0.25, 1e-12);
  EXPECT_NEAR(canvas.Get(2, 0)[0], 0.75, 1e-12);
  EXPECT_NEAR(canvas.Get(3, 0)[0], 1.0, 1e-12);
}

// --- scene geometry against today's libyuv rotation --------------------------------

namespace {

constexpr int kW = 16;
constexpr int kH = 8;
constexpr int64_t kF = 33333;

}  // namespace

TEST(ComposeReference, RotatedSceneMatchesLibyuvRotationPixelForPixel) {
  // Distinct luma per pixel; chroma neutral.
  std::vector<uint8_t> y(kW * kH);
  std::vector<uint8_t> uv(kW * kH / 2, 128);
  for (int i = 0; i < kW * kH; ++i) {
    y[i] = static_cast<uint8_t>(16 + (i * 37) % 200);
  }
  Nv12View src;
  src.width = kW;
  src.height = kH;
  src.y = {y.data(), kW};
  src.uv = {uv.data(), kW};
  // The source as an opaque "image" whose red channel is the luma code / 255.
  Image lumaImage(kW, kH);
  for (int yy = 0; yy < kH; ++yy) {
    for (int xx = 0; xx < kW; ++xx) {
      const double v = y[yy * kW + xx] / 255.0;
      lumaImage.Set(xx, yy, {v, v, v, 1});
    }
  }
  for (int rot : {0, 90, 180, 270}) {
    for (bool mirror : {false, true}) {
      VideoTransform t;
      t.rotationDegrees = rot;
      t.mirrorHorizontal = mirror;
      const bool quarter = rot == 90 || rot == 270;
      const int ow = quarter ? kH : kW;
      const int oh = quarter ? kW : kH;
      std::vector<uint8_t> oy(ow * oh);
      std::vector<uint8_t> ouv(ow * oh / 2);
      MutableNv12 dst;
      dst.y = {oy.data(), ow};
      dst.uv = {ouv.data(), ow};
      ASSERT_TRUE(ColorConvert::RotateNv12(src, &dst, t).ok);

      Timeline tl;
      std::vector<SampleEntry> samples(2);
      samples[1].ptsUs = kF;
      tl.AssignImmutable(samples);
      CompositionInput in;
      in.main.timeline = &tl;
      in.main.width = kW;
      in.main.height = kH;
      in.main.displayWidth = ow;
      in.main.displayHeight = oh;
      in.main.transform = t;
      in.main.nominalFps = {30, 1};
      ASSERT_TRUE(BuildExportPlan({{0, 2 * kF}}, 0, tl.endUs(), &in.plan).ok);
      auto c = Composition::Prepare(std::move(in));
      ASSERT_TRUE(c.ok()) << c.status.errorMessage;
      auto scene = c.value.SceneAt(0);
      ASSERT_TRUE(scene.ok());
      Image canvas;
      ASSERT_TRUE(Render(
          scene.value, [&](const Draw&) { return &lumaImage; }, &canvas));
      ASSERT_EQ(canvas.width, ow);
      ASSERT_EQ(canvas.height, oh);
      int mismatches = 0;
      for (int yy = 0; yy < oh; ++yy) {
        for (int xx = 0; xx < ow; ++xx) {
          const int got = static_cast<int>(std::lround(canvas.Get(xx, yy)[0] * 255.0));
          if (got != oy[yy * ow + xx]) {
            ++mismatches;
          }
        }
      }
      EXPECT_EQ(mismatches, 0) << "rotation " << rot << (mirror ? " mirrored" : "");
    }
  }
}
