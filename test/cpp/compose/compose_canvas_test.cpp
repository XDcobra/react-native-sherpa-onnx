// E23 canvas and framing: the one size function, crop / fit geometry for every
// canvas preset and rotation, validation, and the blur background of a
// letterboxed picture. The geometry is checked against a model that is written
// down independently of the builder (upright picture coordinates), and the
// rendered canvas of a rotated source against the same picture stored
// upright.

#include "reference_renderer.h"

#include "compose/BlurPlan.h"
#include "compose/SceneBuilder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

constexpr int64_t kF = 33333;

struct Preset {
  const char* name;
  int w;
  int h;
};
const Preset kPresets[] = {{"9:16", 1080, 1920}, {"1:1", 1080, 1080},
                           {"4:5", 1080, 1350},  {"16:9", 1920, 1080}};

std::vector<SampleEntry> Cfr(int frames) {
  std::vector<SampleEntry> s(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    s[i].ptsUs = i * kF;
    s[i].dtsUs = s[i].ptsUs;
    s[i].flags = i % 10 == 0 ? kSampleKey : 0;
  }
  return s;
}

/** A clip of coded size `cw` x `ch`, displayed rotated by `rot` (and mirrored). */
struct Clip {
  Timeline timeline;
  VideoSourceInfo info;
  Clip(int cw, int ch, int rot, bool mirror) {
    timeline.AssignImmutable(Cfr(5));
    info.timeline = &timeline;
    info.width = cw;
    info.height = ch;
    const bool quarter = rot == 90 || rot == 270;
    info.displayWidth = quarter ? ch : cw;
    info.displayHeight = quarter ? cw : ch;
    info.transform.rotationDegrees = rot;
    info.transform.mirrorHorizontal = mirror;
    info.nominalFps = {30, 1};
  }
};

CompositionInput Input(const Clip& clip) {
  CompositionInput in;
  in.main = clip.info;
  const Status st = BuildExportPlan({{0, 5 * kF}}, clip.timeline.startUs(),
                                    clip.timeline.endUs(), &in.plan);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return in;
}

/** Canvas position of a point given in the draw's source (coded) pixels. */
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

/**
 * The display transform, written independently: the upright position of a
 * coded point (x, y) of a `cw` x `ch` frame, rotated clockwise by `rot` and
 * then mirrored horizontally.
 */
std::array<double, 2> Upright(double x, double y, double cw, double ch, int rot, bool mirror) {
  double u = x;
  double v = y;
  double uw = cw;
  switch (rot) {
    case 90:
      u = ch - y;
      v = x;
      uw = ch;
      break;
    case 180:
      u = cw - x;
      v = ch - y;
      break;
    case 270:
      u = y;
      v = cw - x;
      uw = ch;
      break;
    default:
      break;
  }
  if (mirror) {
    u = uw - u;
  }
  return {u, v};
}

}  // namespace

// --- One size function -----------------------------------------------------------

TEST(ComposeCanvas, SizeFunctionIsTheCompositionsSizeForEveryPresetRotationAndMaxSide) {
  for (const Preset& p : kPresets) {
    for (int rot : {0, 90, 180, 270}) {
      for (int maxSide : {0, 1920, 640, 360, 97}) {
        Clip clip(1920, 1080, rot, false);
        CompositionInput in = Input(clip);
        in.canvas.width = p.w;
        in.canvas.height = p.h;
        in.maxSide = maxSide;
        auto c = Composition::Prepare(in);
        ASSERT_TRUE(c.ok()) << c.status.errorMessage;
        int w = 0;
        int h = 0;
        CanvasOutputSize(in.canvas, clip.info.displayWidth, clip.info.displayHeight, 1920, 1080,
                         rot, maxSide, &w, &h);
        EXPECT_EQ(c.value.width(), w) << p.name << " " << rot << " " << maxSide;
        EXPECT_EQ(c.value.height(), h) << p.name << " " << rot << " " << maxSide;
        EXPECT_EQ(w % 2, 0);
        EXPECT_EQ(h % 2, 0);
        if (maxSide == 0) {
          EXPECT_EQ(w, p.w);
          EXPECT_EQ(h, p.h);
        } else if (maxSide < std::max(p.w, p.h)) {
          EXPECT_LE(std::max(w, h), maxSide);
          EXPECT_GE(std::max(w, h), maxSide - 2);
        }
      }
    }
  }
}

TEST(ComposeCanvas, WithoutACanvasTheSizeIsTheUprightClip) {
  for (int rot : {0, 90, 180, 270}) {
    Clip clip(1920, 1080, rot, false);
    int w = 0;
    int h = 0;
    CanvasOutputSize({}, clip.info.displayWidth, clip.info.displayHeight, 1920, 1080, rot, 0,
                     &w, &h);
    EXPECT_EQ(w, clip.info.displayWidth);
    EXPECT_EQ(h, clip.info.displayHeight);
    // Display size unknown: the coded size rotated.
    CanvasOutputSize({}, 0, 0, 1920, 1080, rot, 0, &w, &h);
    EXPECT_EQ(w, clip.info.displayWidth);
    EXPECT_EQ(h, clip.info.displayHeight);
  }
}

// --- Fit and crop geometry ---------------------------------------------------------

TEST(ComposeCanvas, ComputeFramingFillCoversTheCanvasAndContainFitsInside) {
  // A 1920 x 1080 picture on a 1080 x 1920 canvas.
  const Framing fill = ComputeFraming(Fit::Fill, std::nullopt, 1920, 1080, 1080, 1920);
  EXPECT_DOUBLE_EQ(fill.dest.x, 0);
  EXPECT_DOUBLE_EQ(fill.dest.w, 1080);
  EXPECT_DOUBLE_EQ(fill.dest.h, 1920);
  EXPECT_TRUE(fill.coversCanvas);
  // The window has the canvas aspect, full picture height, centred.
  EXPECT_NEAR(fill.window.h, 1080, 1e-9);
  EXPECT_NEAR(fill.window.w, 1080.0 * 1080 / 1920, 1e-9);
  EXPECT_NEAR(fill.window.x, (1920 - fill.window.w) / 2, 1e-9);
  EXPECT_NEAR(fill.window.y, 0, 1e-9);

  const Framing contain = ComputeFraming(Fit::Contain, std::nullopt, 1920, 1080, 1080, 1920);
  EXPECT_DOUBLE_EQ(contain.dest.w, 1080);
  EXPECT_DOUBLE_EQ(contain.dest.h, 608);  // 1080 * 1080 / 1920 = 607.5, whole pixels
  EXPECT_DOUBLE_EQ(contain.dest.x, 0);
  EXPECT_DOUBLE_EQ(contain.dest.y, (1920 - 608) / 2);
  EXPECT_FALSE(contain.coversCanvas);
  EXPECT_DOUBLE_EQ(contain.window.w, 1920);
  EXPECT_DOUBLE_EQ(contain.window.h, 1080);

  // The same aspect: contain is the canvas.
  const Framing same = ComputeFraming(Fit::Contain, std::nullopt, 1920, 1080, 960, 540);
  EXPECT_TRUE(same.coversCanvas);
  const Framing stretch = ComputeFraming(Fit::Stretch, std::nullopt, 1920, 1080, 1080, 1920);
  EXPECT_DOUBLE_EQ(stretch.window.w, 1920);
  EXPECT_DOUBLE_EQ(stretch.dest.h, 1920);
}

TEST(ComposeCanvas, CropZoomsAroundItsCentreAndNeverLeavesThePicture) {
  CropSpec c;
  c.zoom = 2;
  c.x = 0.5;
  c.y = 0.5;
  Framing f = ComputeFraming(Fit::Fill, c, 1920, 1080, 1920, 1080);
  EXPECT_NEAR(f.window.w, 960, 1e-9);
  EXPECT_NEAR(f.window.h, 540, 1e-9);
  EXPECT_NEAR(f.window.x, 480, 1e-9);
  EXPECT_NEAR(f.window.y, 270, 1e-9);
  // Off the edge: clamped inside.
  c.x = 0.0;
  c.y = 1.0;
  f = ComputeFraming(Fit::Fill, c, 1920, 1080, 1920, 1080);
  EXPECT_NEAR(f.window.x, 0, 1e-9);
  EXPECT_NEAR(f.window.y, 540, 1e-9);
  // Fill into a portrait canvas: the window is the canvas aspect / zoom.
  c.zoom = 3;
  c.x = 0.25;
  c.y = 0.5;
  f = ComputeFraming(Fit::Fill, c, 1920, 1080, 1080, 1920);
  EXPECT_NEAR(f.window.h, 360, 1e-9);
  EXPECT_NEAR(f.window.w, 360.0 * 1080 / 1920, 1e-9);
  EXPECT_NEAR(f.window.x + f.window.w / 2, 480, 1e-9);
  // Contain: the zoomed window goes into the same dest.
  const Framing plain = ComputeFraming(Fit::Contain, std::nullopt, 1920, 1080, 1080, 1920);
  c.zoom = 2;
  f = ComputeFraming(Fit::Contain, c, 1920, 1080, 1080, 1920);
  EXPECT_DOUBLE_EQ(f.dest.x, plain.dest.x);
  EXPECT_DOUBLE_EQ(f.dest.y, plain.dest.y);
  EXPECT_DOUBLE_EQ(f.dest.w, plain.dest.w);
  EXPECT_DOUBLE_EQ(f.dest.h, plain.dest.h);
  EXPECT_NEAR(f.window.w, 960, 1e-9);
  EXPECT_NEAR(f.window.x + f.window.w / 2, 480, 1e-9);
}

TEST(ComposeCanvas, UprightToCodedInvertsTheDisplayTransform) {
  const RectD w{100, 40, 300, 120};
  for (int rot : {0, 90, 180, 270}) {
    for (bool mirror : {false, true}) {
      const double cw = 1920;
      const double ch = 1080;
      const bool quarter = rot == 90 || rot == 270;
      const double uw = quarter ? ch : cw;
      const double uh = quarter ? cw : ch;
      const RectD coded = UprightToCoded(w, uw, uh, rot, mirror, cw, ch);
      // Both corners of the coded rect map to the corners of the window.
      const auto a = Upright(coded.x, coded.y, cw, ch, rot, mirror);
      const auto b = Upright(coded.x + coded.w, coded.y + coded.h, cw, ch, rot, mirror);
      EXPECT_NEAR(std::min(a[0], b[0]), w.x, 1e-9) << rot << mirror;
      EXPECT_NEAR(std::max(a[0], b[0]), w.x + w.w, 1e-9) << rot << mirror;
      EXPECT_NEAR(std::min(a[1], b[1]), w.y, 1e-9) << rot << mirror;
      EXPECT_NEAR(std::max(a[1], b[1]), w.y + w.h, 1e-9) << rot << mirror;
    }
  }
}

namespace {

Result<Scene> SceneOf(const Clip& clip, int cw, int ch, Fit fit, std::optional<CropSpec> crop,
                      int maxSide, BackgroundKind bg = BackgroundKind::Color,
                      double radius = 0) {
  CompositionInput in = Input(clip);
  in.canvas.width = cw;
  in.canvas.height = ch;
  in.canvas.background = bg;
  in.canvas.blurRadius = radius;
  in.maxSide = maxSide;
  in.looks.resize(1);
  in.looks[0].fit = fit;
  in.looks[0].crop = crop;
  auto c = Composition::Prepare(in);
  EXPECT_TRUE(c.ok()) << c.status.errorMessage;
  if (!c.ok()) {
    return Result<Scene>();
  }
  return c.value.SceneAt(0);
}

}  // namespace

TEST(ComposeCanvas, EveryPresetRotationAndMirrorPlacesThePictureLikeTheModel) {
  for (const Preset& p : kPresets) {
    for (int rot : {0, 90, 180, 270}) {
      for (bool mirror : {false, true}) {
        for (bool portraitCoded : {false, true}) {
          const int cw0 = portraitCoded ? 1080 : 1920;
          const int ch0 = portraitCoded ? 1920 : 1080;
          Clip clip(cw0, ch0, rot, mirror);
          const double dw = clip.info.displayWidth;
          const double dh = clip.info.displayHeight;
          for (Fit fit : {Fit::Fill, Fit::Contain}) {
            auto s = SceneOf(clip, p.w, p.h, fit, std::nullopt, 0);
            ASSERT_TRUE(s.ok()) << s.status.errorMessage;
            ASSERT_EQ(s.value.draws.size(), 1u);
            const Draw& d = s.value.draws[0];
            const double scale = fit == Fit::Fill ? std::max(p.w / dw, p.h / dh)
                                                  : std::min(p.w / dw, p.h / dh);
            // Four coded corners and the centre, through the draw, against the model.
            const std::array<std::array<double, 2>, 5> pts = {
                {{0, 0}, {double(cw0), 0}, {0, double(ch0)}, {double(cw0), double(ch0)},
                 {cw0 / 2.0, ch0 / 2.0}}};
            for (const auto& pt : pts) {
              const auto got = ToCanvas(d, pt[0], pt[1]);
              const auto up = Upright(pt[0], pt[1], cw0, ch0, rot, mirror);
              const double ex = (up[0] - dw / 2) * scale + p.w / 2.0;
              const double ey = (up[1] - dh / 2) * scale + p.h / 2.0;
              if (fit == Fit::Fill) {
                // The window is cropped from the source rect: model positions of
                // corners may be outside the canvas; the draw maps them the same.
                EXPECT_NEAR(got[0], ex, 1e-6) << p.name << " r" << rot << " m" << mirror;
                EXPECT_NEAR(got[1], ey, 1e-6) << p.name << " r" << rot << " m" << mirror;
              } else {
                // Contain rounds the dest to whole pixels: within one pixel.
                EXPECT_NEAR(got[0], ex, 1.0) << p.name << " r" << rot << " m" << mirror;
                EXPECT_NEAR(got[1], ey, 1.0) << p.name << " r" << rot << " m" << mirror;
              }
            }
          }
        }
      }
    }
  }
}

TEST(ComposeCanvas, CropGeometryOnAPortraitCanvasForEveryRotation) {
  for (int rot : {0, 90, 180, 270}) {
    Clip clip(1920, 1080, rot, false);
    const double dw = clip.info.displayWidth;
    const double dh = clip.info.displayHeight;
    CropSpec crop;
    crop.x = 0.3;
    crop.y = 0.6;
    crop.zoom = 2.5;
    auto s = SceneOf(clip, 1080, 1920, Fit::Fill, crop, 0);
    ASSERT_TRUE(s.ok());
    const Draw& d = s.value.draws[0];
    // Model: the window is the canvas aspect / zoom, centred on (x, y) clamped.
    const double cover = std::max(1080 / dw, 1920 / dh);
    const double ww = 1080 / cover / crop.zoom;
    const double wh = 1920 / cover / crop.zoom;
    const double wx = std::clamp(crop.x * dw - ww / 2, 0.0, dw - ww);
    const double wy = std::clamp(crop.y * dh - wh / 2, 0.0, dh - wh);
    // The window's corners land on the canvas corners (through the rotation).
    const double cw0 = 1920;
    const double ch0 = 1080;
    for (int i = 0; i < 4; ++i) {
      const double u = wx + (i & 1 ? ww : 0);
      const double v = wy + (i & 2 ? wh : 0);
      // Find the coded point whose upright position is (u, v): search the 4
      // candidates by inverting `Upright` with the builder-independent map.
      std::array<double, 2> coded{0, 0};
      switch (rot) {
        case 0: coded = {u, v}; break;
        case 90: coded = {v, ch0 - u}; break;
        case 180: coded = {cw0 - u, ch0 - v}; break;
        default: coded = {cw0 - v, u}; break;
      }
      const auto got = ToCanvas(d, coded[0], coded[1]);
      EXPECT_NEAR(got[0], (i & 1) ? 1080 : 0, 1e-6) << rot << " " << i;
      EXPECT_NEAR(got[1], (i & 2) ? 1920 : 0, 1e-6) << rot << " " << i;
    }
  }
}

// --- The scene of a letterboxed picture --------------------------------------------

TEST(ComposeCanvas, BlurBackgroundOnlyWhereTheBackgroundShows) {
  Clip clip(1920, 1080, 0, false);
  // Contain on a portrait canvas: a blurred copy of the picture fills the canvas.
  auto s = SceneOf(clip, 1080, 1920, Fit::Contain, std::nullopt, 0, BackgroundKind::Blur, 40);
  ASSERT_TRUE(s.ok());
  const Background& bg = s.value.canvas.background;
  EXPECT_EQ(bg.kind, BackgroundKind::Blur);
  EXPECT_DOUBLE_EQ(bg.blur.radius, 40);
  EXPECT_EQ(bg.blur.source.kind, DrawKind::Video);
  EXPECT_EQ(bg.blur.source.frameIndex, s.value.draws[0].source.frameIndex);
  // The blurred copy covers the canvas (picture filling it).
  const Framing cover = ComputeFraming(Fit::Fill, std::nullopt, 1920, 1080, 1080, 1920);
  EXPECT_DOUBLE_EQ(bg.blur.dst.width, 1080);
  EXPECT_DOUBLE_EQ(bg.blur.dst.height, 1920);
  EXPECT_NEAR(bg.blur.srcRect.w, cover.window.w, 1e-9);
  // Fill covers the canvas: no blur is needed.
  s = SceneOf(clip, 1080, 1920, Fit::Fill, std::nullopt, 0, BackgroundKind::Blur, 40);
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s.value.canvas.background.kind, BackgroundKind::Color);
  // The radius follows the output size: half the canvas, half the radius.
  s = SceneOf(clip, 1080, 1920, Fit::Contain, std::nullopt, 960, BackgroundKind::Blur, 40);
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s.value.canvas.width, 540);
  EXPECT_EQ(s.value.canvas.height, 960);
  EXPECT_NEAR(s.value.canvas.background.blur.radius, 20, 1e-9);
  // A blank has nothing to blur: its background is the colour.
  CompositionInput in = Input(clip);
  in.plan = {};
  ASSERT_TRUE(BuildExportPlan({ExportRange::Blank(kF * 3)}, 0, 5 * kF, &in.plan).ok);
  in.canvas = {1080, 1920, BackgroundKind::Blur, {0.2, 0.4, 0.6}, 40};
  auto c = Composition::Prepare(in);
  ASSERT_TRUE(c.ok()) << c.status.errorMessage;
  auto blank = c.value.SceneAt(0);
  ASSERT_TRUE(blank.ok());
  EXPECT_TRUE(blank.value.blank);
  EXPECT_EQ(blank.value.canvas.background.kind, BackgroundKind::Color);
  EXPECT_GT(blank.value.canvas.background.color.b, blank.value.canvas.background.color.r);
}

TEST(ComposeCanvas, BackgroundColourIsEncodedForTheOutput) {
  Clip clip(1920, 1080, 0, false);
  CompositionInput in = Input(clip);
  in.canvas = {1080, 1920, BackgroundKind::Color, {1.0, 0.5, 0.0}, 0};
  in.looks.resize(1);
  in.looks[0].fit = Fit::Contain;
  auto c = Composition::Prepare(in);
  ASSERT_TRUE(c.ok());
  auto s = c.value.SceneAt(0);
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s.value.canvas.background.kind, BackgroundKind::Color);
  EXPECT_NEAR(s.value.canvas.background.color.r, 1.0, 1e-9);
  EXPECT_NEAR(s.value.canvas.background.color.b, 0.0, 1e-9);
  EXPECT_GT(s.value.canvas.background.color.g, 0.0);
}

TEST(ComposeCanvas, InvalidCanvasAndCropAreRejected) {
  Clip clip(1920, 1080, 0, false);
  auto rejects = [&](void (*mutate)(CompositionInput*)) {
    CompositionInput in = Input(clip);
    in.looks.resize(1);
    mutate(&in);
    auto c = Composition::Prepare(in);
    EXPECT_FALSE(c.ok());
    EXPECT_EQ(c.status.errorCode, kErrInvalidArgument);
  };
  rejects([](CompositionInput* in) { in->canvas.width = 1080; });
  rejects([](CompositionInput* in) { in->canvas.height = 1080; });
  rejects([](CompositionInput* in) { in->canvas.width = 20000; in->canvas.height = 100; });
  rejects([](CompositionInput* in) { in->canvas.width = -2; in->canvas.height = 100; });
  rejects([](CompositionInput* in) { in->canvas.blurRadius = -1; });
  rejects([](CompositionInput* in) { in->canvas.blurRadius = 5000; });
  rejects([](CompositionInput* in) { in->looks[0].crop = CropSpec{0.5, 0.5, 0.5}; });
  rejects([](CompositionInput* in) { in->looks[0].crop = CropSpec{1.5, 0.5, 1}; });
  rejects([](CompositionInput* in) { in->looks[0].crop = CropSpec{0.5, -0.1, 1}; });
  rejects([](CompositionInput* in) { in->looks[0].crop = CropSpec{0.5, 0.5, 100}; });
  rejects([](CompositionInput* in) { in->looks[0].crop = CropSpec{NAN, 0.5, 1}; });
}

TEST(ComposeCanvas, NoCanvasAndNoLookIsTodaysStretch) {
  Clip clip(1920, 1080, 90, false);
  CompositionInput in = Input(clip);
  auto c = Composition::Prepare(in);
  ASSERT_TRUE(c.ok());
  auto s = c.value.SceneAt(0);
  ASSERT_TRUE(s.ok());
  const Draw& d = s.value.draws[0];
  EXPECT_DOUBLE_EQ(d.srcRect.x, 0);
  EXPECT_DOUBLE_EQ(d.srcRect.w, 1920);
  EXPECT_DOUBLE_EQ(d.dst.width, c.value.height());
  EXPECT_DOUBLE_EQ(d.dst.height, c.value.width());
  EXPECT_EQ(s.value.canvas.background.kind, BackgroundKind::Color);
}

// --- The rendered canvas of a rotated source = the same picture stored upright -------

namespace {

using reference::Image;

/** An asymmetric upright test picture (no symmetry under flips or transposition). */
Image UprightPicture(int w, int h) {
  Image img(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double r = static_cast<double>(x) / std::max(w - 1, 1);
      const double g = static_cast<double>(y) / std::max(h - 1, 1);
      const double b = ((x * 7 + y * 3) % 11) / 11.0;
      img.Set(x, y, {r, g, b, 1.0});
    }
  }
  return img;
}

/** The coded frame that displays as `up` under rotation `rot` and mirror `m`. */
Image CodedFor(const Image& up, int rot, bool mirror) {
  const bool quarter = rot == 90 || rot == 270;
  const int cw = quarter ? up.height : up.width;
  const int ch = quarter ? up.width : up.height;
  Image coded(cw, ch);
  for (int y = 0; y < ch; ++y) {
    for (int x = 0; x < cw; ++x) {
      int u = x;
      int v = y;
      int uw = cw;
      switch (rot) {
        case 90: u = ch - 1 - y; v = x; uw = ch; break;
        case 180: u = cw - 1 - x; v = ch - 1 - y; break;
        case 270: u = y; v = cw - 1 - x; uw = ch; break;
        default: break;
      }
      if (mirror) u = uw - 1 - u;
      coded.Set(x, y, up.Get(u, v));
    }
  }
  return coded;
}

Image RenderScene(const Scene& s, const Image& source) {
  Image canvas;
  EXPECT_TRUE(reference::Render(s, [&](const Draw&) { return &source; }, &canvas));
  return canvas;
}

}  // namespace

TEST(ComposeCanvas, RotatedAndMirroredSourcesRenderLikeTheUprightPicture) {
  // Small versions of the presets (maxSide 96) of a 64 x 36 landscape picture.
  const Image up = UprightPicture(64, 36);
  CropSpec crop;
  crop.x = 0.7;
  crop.y = 0.3;
  crop.zoom = 1.6;
  for (const Preset& p : kPresets) {
    for (int rot : {90, 180, 270}) {
      for (bool mirror : {false, true}) {
        for (Fit fit : {Fit::Fill, Fit::Contain}) {
          for (bool useCrop : {false, true}) {
            const std::optional<CropSpec> cr = useCrop ? std::optional<CropSpec>(crop)
                                                       : std::nullopt;
            Clip upright(64, 36, 0, false);
            auto a = SceneOf(upright, p.w, p.h, fit, cr, 96);
            const Image coded = CodedFor(up, rot, mirror);
            Clip rotated(coded.width, coded.height, rot, mirror);
            auto b = SceneOf(rotated, p.w, p.h, fit, cr, 96);
            ASSERT_TRUE(a.ok());
            ASSERT_TRUE(b.ok());
            const Image ia = RenderScene(a.value, up);
            const Image ib = RenderScene(b.value, coded);
            ASSERT_EQ(ia.width, ib.width);
            ASSERT_EQ(ia.height, ib.height);
            double worst = 0;
            for (size_t i = 0; i < ia.px.size(); ++i) {
              worst = std::max(worst, std::abs(ia.px[i] - ib.px[i]));
            }
            EXPECT_LT(worst, 1e-6) << p.name << " rot " << rot << " mirror " << mirror
                                   << " fit " << static_cast<int>(fit) << " crop " << useCrop;
          }
        }
      }
    }
  }
}

// --- The blur pipeline against a true Gaussian ---------------------------------------

TEST(ComposeCanvas, BlurPlanHalvesUntilTheSigmaIsSmallAndKeepsTheKernelShort) {
  for (double sigma : {1.0, 8.0, 20.0, 40.0, 100.0, 256.0}) {
    const BlurPlan plan = PlanBlur(1080, 1920, sigma);
    ASSERT_GE(plan.widths.size(), 1u);
    EXPECT_EQ(plan.widths[0], 540);
    EXPECT_EQ(plan.heights[0], 960);
    EXPECT_LE(plan.sigmaX, kBlurTargetSigma * 1.05) << sigma;  // target sizes round up
    EXPECT_LE(plan.sigmaY, kBlurTargetSigma * 1.05) << sigma;
    EXPECT_LE(plan.tapsX, kBlurMaxTaps);
    EXPECT_LE(plan.tapsY, kBlurMaxTaps);
    EXPECT_GE(plan.tapsX, 1);
    // Equal in canvas pixels on both axes.
    EXPECT_NEAR(plan.sigmaX / plan.widths.back() * 1080, sigma, 1e-6);
    EXPECT_NEAR(plan.sigmaY / plan.heights.back() * 1920, sigma, 1e-6);
  }
}

TEST(ComposeCanvas, DownsampledBlurMatchesAFullResolutionGaussian) {
  // A picture with edges and texture, blurred by the pipeline and by a true
  // Gaussian at full size: the downsampled pipeline must stay close (PSNR).
  const int w = 192;
  const int h = 256;
  Image src(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const bool box = x > 40 && x < 120 && y > 60 && y < 190;
      const double t = ((x / 8 + y / 8) % 2) ? 0.9 : 0.15;
      src.Set(x, y, {box ? 1.0 : t, box ? 0.2 : 0.4 + 0.5 * x / w, box ? 0.1 : t * y / h, 1.0});
    }
  }
  for (double sigma : {8.0, 24.0, 48.0}) {
    BlurBackground bg;
    bg.radius = sigma;
    bg.source.kind = DrawKind::Video;
    bg.source.width = w;
    bg.source.height = h;
    bg.srcRect = {0, 0, double(w), double(h)};
    bg.dst = {w / 2.0, h / 2.0, double(w), double(h), 0, false};
    Image got(w, h);
    reference::Clear(&got, {0, 0, 0, 1});
    reference::BlurBackgroundInto(&got, bg, src, nullptr);
    const Image want = reference::GaussianBlurFull(src, sigma);
    double mse = 0;
    for (size_t i = 0; i < got.px.size(); ++i) {
      if (i % 4 == 3) continue;
      const double d = got.px[i] - want.px[i];
      mse += d * d;
    }
    mse /= got.px.size() * 0.75;
    const double psnr = mse <= 0 ? 99 : 10 * std::log10(1.0 / mse);
    EXPECT_GT(psnr, 34.0) << "sigma " << sigma;
  }
}
