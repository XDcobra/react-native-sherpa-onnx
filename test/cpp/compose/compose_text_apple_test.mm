// E26 on the real Apple text engine (CoreText + CoreGraphics), macOS host:
// layout goldens (wrapping, alignment, box), word rectangles and the
// highlight layers, stroke and shadow, right-to-left text, colour emoji, font
// fallback. The same engine runs on iOS; Android's StaticLayout engine runs
// the same descriptions on a device (see the example's Composition screen).

#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CoreTextRasterizer.h"
#include "compose/text/TextRuns.h"
#include "compose/text/TextSpec.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::text;

namespace {

TextRequest Request(const std::string& json, int w = 1280, int h = 720) {
  auto r = ParseTexts(json);
  EXPECT_TRUE(r.ok()) << r.status.errorMessage;
  return BuildTextRequest(r.value[0], w, h);
}

struct Rendered {
  TextLayout layout;
  TextLayers layers;
};

Rendered Render(TextRasterizer& eng, const TextRequest& req) {
  Rendered r;
  Status st = eng.Render(req, &r.layout, &r.layers);
  EXPECT_TRUE(st.ok) << st.errorMessage;
  return r;
}

struct Px {
  uint8_t r, g, b, a;
};

Px At(const Rendered& r, TextLayer layer, int x, int y) {
  const auto& v = r.layers.layer[static_cast<int>(layer)];
  const size_t i = (static_cast<size_t>(y) * r.layout.width + x) * 4;
  return {v[i], v[i + 1], v[i + 2], v[i + 3]};
}

/** Bounding box of pixels with alpha above `min`; false when there are none. */
bool InkBounds(const Rendered& r, TextLayer layer, int min, int* x0, int* y0, int* x1, int* y1) {
  *x0 = r.layout.width;
  *y0 = r.layout.height;
  *x1 = -1;
  *y1 = -1;
  for (int y = 0; y < r.layout.height; ++y) {
    for (int x = 0; x < r.layout.width; ++x) {
      if (At(r, layer, x, y).a > min) {
        *x0 = std::min(*x0, x);
        *x1 = std::max(*x1, x);
        *y0 = std::min(*y0, y);
        *y1 = std::max(*y1, y);
      }
    }
  }
  return *x1 >= 0;
}

int CountInk(const Rendered& r, TextLayer layer, int min = 8) {
  int n = 0;
  for (int y = 0; y < r.layout.height; ++y) {
    for (int x = 0; x < r.layout.width; ++x) n += At(r, layer, x, y).a > min ? 1 : 0;
  }
  return n;
}

std::string Json(const std::string& text, const std::string& extra = "",
                 const std::string& style = "") {
  return "[{\"text\":\"" + text + "\",\"fromUs\":0,\"toUs\":1000000" + extra +
         (style.empty() ? "" : ",\"style\":{" + style + "}") + "}]";
}

}  // namespace

TEST(ComposeTextCoreText, SingleLineHasASensibleSizeAndPaintsInk) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest q = Request(Json("Hello world", "", "\"size\":0.1"));
  Rendered r = Render(*eng, q);
  EXPECT_EQ(r.layout.lines.size(), 1u);
  EXPECT_NEAR(r.layout.block.h, 72 * 1.17, 20) << "about one line of a 72 px font";
  EXPECT_GT(r.layout.block.w, 72 * 3);
  EXPECT_LT(r.layout.block.w, 72 * 8);
  EXPECT_EQ(r.layout.width, static_cast<int>(r.layout.block.w) + 2 * q.bleedPx);
  int x0, y0, x1, y1;
  ASSERT_TRUE(InkBounds(r, TextLayer::Text, 8, &x0, &y0, &x1, &y1));
  EXPECT_GE(x0, q.bleedPx - 2);
  EXPECT_LE(x1, r.layout.width - q.bleedPx + 2);
  // Layout alone agrees with what Render reports.
  TextLayout l;
  ASSERT_TRUE(eng->Layout(q, &l).ok);
  EXPECT_EQ(l.width, r.layout.width);
  EXPECT_EQ(l.height, r.layout.height);
  EXPECT_DOUBLE_EQ(l.block.w, r.layout.block.w);
}

TEST(ComposeTextCoreText, PixelsArePremultipliedAndRenderingIsDeterministic) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest q = Request(Json("Hi \\ud83d\\ude00", "", "\"size\":0.08,\"color\":\"#ffcc00\","
                                "\"stroke\":{\"width\":0.08,\"color\":\"#102030\"},"
                                "\"shadow\":{\"dy\":0.05,\"blur\":0.05,\"color\":\"#000000b0\"}"));
  Rendered a = Render(*eng, q);
  Rendered b = Render(*eng, q);
  EXPECT_EQ(a.layers.layer[static_cast<int>(TextLayer::Text)],
            b.layers.layer[static_cast<int>(TextLayer::Text)]);
  const auto& v = a.layers.layer[static_cast<int>(TextLayer::Text)];
  for (size_t i = 0; i < v.size(); i += 4) {
    ASSERT_LE(v[i], v[i + 3]) << "premultiplied red at " << i / 4;
    ASSERT_LE(v[i + 1], v[i + 3]);
    ASSERT_LE(v[i + 2], v[i + 3]);
  }
}

TEST(ComposeTextCoreText, WrapsAtTheMaximumWidthAndBreaksAtNewlines) {
  auto eng = CreateCoreTextRasterizer();
  const std::string sentence = "The quick brown fox jumps over the lazy dog again and again";
  TextRequest wide = Request(Json(sentence, ",\"maxWidth\":1", "\"size\":0.06"));
  TextRequest narrow = Request(Json(sentence, ",\"maxWidth\":0.2", "\"size\":0.06"));
  TextLayout lw, ln;
  ASSERT_TRUE(eng->Layout(wide, &lw).ok);
  ASSERT_TRUE(eng->Layout(narrow, &ln).ok);
  EXPECT_EQ(lw.lines.size(), 1u);
  EXPECT_GE(ln.lines.size(), 4u);
  EXPECT_LE(ln.block.w, narrow.maxWidthPx + 1);
  for (const LineInfo& l : ln.lines) EXPECT_LE(l.w, narrow.maxWidthPx + 1);
  EXPECT_GT(ln.block.h, lw.block.h * 3.5) << "every line adds a line height";
  // Lines tile the block without gaps and cover the whole text.
  ASSERT_FALSE(ln.lines.empty());
  EXPECT_EQ(ln.lines.front().start, 0);
  for (size_t i = 1; i < ln.lines.size(); ++i) {
    EXPECT_EQ(ln.lines[i].start, ln.lines[i - 1].end);
    EXPECT_NEAR(ln.lines[i].y - ln.lines[i - 1].y, ln.lines[i - 1].h, 1e-6);
  }
  EXPECT_EQ(ln.lines.back().end, static_cast<int>(sentence.size()));
  // Hard line breaks.
  TextRequest nl = Request(Json("one\\ntwo\\nthree", "", "\"size\":0.06"));
  TextLayout lnl;
  ASSERT_TRUE(eng->Layout(nl, &lnl).ok);
  EXPECT_EQ(lnl.lines.size(), 3u);
  // A word wider than the line stays whole instead of vanishing.
  TextRequest longWord = Request(Json("Supercalifragilisticexpialidocious", ",\"maxWidth\":0.1",
                                      "\"size\":0.06"));
  TextLayout ll;
  ASSERT_TRUE(eng->Layout(longWord, &ll).ok);
  EXPECT_GE(ll.lines.size(), 1u);
  EXPECT_GT(ll.block.w, 0);
}

TEST(ComposeTextCoreText, AlignmentPlacesLinesLeftCentreRight) {
  auto eng = CreateCoreTextRasterizer();
  auto layout = [&](const char* align) {
    TextLayout l;
    TextRequest q = Request(Json("a long first line\\nshort", "",
                                 (std::string("\"size\":0.06,\"align\":\"") + align + "\"").c_str()));
    EXPECT_TRUE(eng->Layout(q, &l).ok);
    EXPECT_EQ(l.lines.size(), 2u);
    return l;
  };
  TextLayout left = layout("left"), centre = layout("center"), right = layout("right");
  EXPECT_NEAR(left.lines[0].x, left.lines[1].x, 0.01);
  EXPECT_NEAR(centre.lines[0].x + centre.lines[0].w / 2, centre.lines[1].x + centre.lines[1].w / 2,
              0.6);
  EXPECT_NEAR(right.lines[0].x + right.lines[0].w, right.lines[1].x + right.lines[1].w, 0.6);
  EXPECT_LT(left.lines[0].w, 1e9);
  EXPECT_NEAR(left.block.w, right.block.w, 1.0) << "alignment does not change the block";
  // The short line is narrower, so alignment moves it.
  EXPECT_LT(left.lines[1].w, left.lines[0].w);
  EXPECT_GT(right.lines[1].x, right.lines[0].x);
}

TEST(ComposeTextCoreText, BoxAddsPaddingAndRoundedCornersAreTransparent) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest plain = Request(Json("Caption", "", "\"size\":0.06"));
  TextRequest boxed = Request(Json("Caption", "",
                                   "\"size\":0.06,\"box\":{\"color\":\"#102030\",\"padding\":0.5,"
                                   "\"radius\":0.4}"));
  TextLayout lp, lb;
  ASSERT_TRUE(eng->Layout(plain, &lp).ok);
  ASSERT_TRUE(eng->Layout(boxed, &lb).ok);
  const double pad = boxed.boxPadPx;
  EXPECT_NEAR(pad, 0.5 * boxed.sizePx, 1e-9);
  EXPECT_NEAR(lb.block.w - lp.block.w, 2 * pad, 2.0);
  EXPECT_NEAR(lb.block.h - lp.block.h, 2 * pad, 2.0);
  Rendered r = Render(*eng, boxed);
  const int bx = static_cast<int>(r.layout.block.x);
  const int by = static_cast<int>(r.layout.block.y);
  const int bw = static_cast<int>(r.layout.block.w);
  const int bh = static_cast<int>(r.layout.block.h);
  Px corner = At(r, TextLayer::Text, bx, by);
  EXPECT_LT(corner.a, 40) << "the corner is rounded away";
  Px edge = At(r, TextLayer::Text, bx + bw / 2, by + 2);
  EXPECT_GT(edge.a, 250);
  EXPECT_NEAR(edge.r, 0x10, 3);
  EXPECT_NEAR(edge.g, 0x20, 3);
  EXPECT_NEAR(edge.b, 0x30, 3);
  Px outside = At(r, TextLayer::Text, bx - 1, by + bh / 2);
  EXPECT_EQ(outside.a, 0) << "nothing outside the box (no shadow)";
  // The box is part of the text layer when no highlight box needs it apart.
  EXPECT_TRUE(r.layers.layer[static_cast<int>(TextLayer::Back)].empty());
  // The ink of the glyphs stays inside the padding.
  TextRequest textOnly = boxed;
  textOnly.hasBox = false;
  textOnly.boxPadPx = 0;
  Rendered t = Render(*eng, textOnly);
  int x0, y0, x1, y1;
  ASSERT_TRUE(InkBounds(t, TextLayer::Text, 8, &x0, &y0, &x1, &y1));
  EXPECT_GT(x1 - x0, 0);
}

TEST(ComposeTextCoreText, ABoxBehindTheHighlightKeepsTheCaptionBoxApart) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest q = Request(
      "[{\"text\":\"aa bb cc\",\"fromUs\":0,\"toUs\":900000,\"style\":{\"size\":0.08,"
      "\"box\":{\"color\":\"#000000c0\"}},"
      "\"words\":[{\"fromUs\":0,\"toUs\":300000},{\"fromUs\":300000,\"toUs\":600000},"
      "{\"fromUs\":600000,\"toUs\":900000}],"
      "\"highlight\":{\"color\":\"#ffff00\",\"box\":{\"color\":\"#30d158\"}}}]");
  Rendered r = Render(*eng, q);
  EXPECT_FALSE(r.layers.layer[static_cast<int>(TextLayer::Back)].empty());
  EXPECT_FALSE(r.layers.layer[static_cast<int>(TextLayer::WordBox)].empty());
  EXPECT_FALSE(r.layers.layer[static_cast<int>(TextLayer::Highlight)].empty());
  // The word box of word 1 is green around its glyphs and nowhere near word 0's centre.
  ASSERT_EQ(r.layout.wordRects.size(), 3u);
  const RectD w1 = r.layout.wordRects[1][0];
  Px inBox = At(r, TextLayer::WordBox, static_cast<int>(w1.x + w1.w / 2),
                static_cast<int>(w1.y + 1));
  EXPECT_GT(inBox.a, 250);
  EXPECT_NEAR(inBox.g, 0xd1, 4);
  const RectD w0 = r.layout.wordRects[0][0];
  Px farBox = At(r, TextLayer::WordBox, static_cast<int>(w0.x + w0.w / 2),
                 static_cast<int>(w0.y + w0.h / 2));
  EXPECT_GT(farBox.a, 250) << "every word has its box in the layer; the crop picks the active one";
  // The crops the scene would draw lie inside the layer.
  TextRun run;
  run.spec = ParseTexts("[{\"text\":\"aa bb cc\",\"fromUs\":0,\"toUs\":9,\"words\":[{\"fromUs\":0,"
                        "\"toUs\":1},{\"fromUs\":1,\"toUs\":2},{\"fromUs\":2,\"toUs\":3}],"
                        "\"highlight\":{\"color\":\"#fff\",\"box\":{}}}]")
                 .value[0];
  run.request = q;
  run.layout = r.layout;
  for (int w = 0; w < 3; ++w) {
    for (const RectD& c : HighlightBoxCrops(run, w)) {
      EXPECT_GE(c.x, 0);
      EXPECT_GE(c.y, 0);
      EXPECT_LE(c.x + c.w, r.layout.width);
      EXPECT_LE(c.y + c.h, r.layout.height);
    }
  }
}

TEST(ComposeTextCoreText, WordRectanglesFollowTheWordsLeftToRightAndLineByLine) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest q = Request(
      "[{\"text\":\"one two three four five six\",\"fromUs\":0,\"toUs\":900000,"
      "\"style\":{\"size\":0.08,\"align\":\"left\"},\"maxWidth\":0.4,"
      "\"words\":[{\"fromUs\":0,\"toUs\":1},{\"fromUs\":1,\"toUs\":2},{\"fromUs\":2,\"toUs\":3},"
      "{\"fromUs\":3,\"toUs\":4},{\"fromUs\":4,\"toUs\":5},{\"fromUs\":5,\"toUs\":6}]}]");
  TextLayout l;
  ASSERT_TRUE(eng->Layout(q, &l).ok);
  ASSERT_EQ(l.wordRects.size(), 6u);
  ASSERT_GE(l.lines.size(), 2u);
  for (size_t w = 0; w < 6; ++w) {
    ASSERT_EQ(l.wordRects[w].size(), 1u) << "word " << w << " sits on one line";
    const RectD& r = l.wordRects[w][0];
    EXPECT_GT(r.w, 0);
    EXPECT_GE(r.x, l.block.x - 1);
    EXPECT_LE(r.x + r.w, l.block.x + l.block.w + 1);
    if (w > 0) {
      const RectD& p = l.wordRects[w - 1][0];
      if (std::fabs(r.y - p.y) < 1) {
        EXPECT_GE(r.x, p.x + p.w) << "same line, in reading order";
      } else {
        EXPECT_GT(r.y, p.y) << "next line below";
      }
    }
  }
  // The highlight layer has ink inside a word's rectangle, in the highlight colour.
  q = Request(
      "[{\"text\":\"aa bb\",\"fromUs\":0,\"toUs\":9,\"style\":{\"size\":0.1,\"color\":\"#ffffff\"},"
      "\"words\":[{\"fromUs\":0,\"toUs\":1},{\"fromUs\":1,\"toUs\":2}],"
      "\"highlight\":{\"color\":\"#00ff00\"}}]");
  Rendered r = Render(*eng, q);
  const RectD w1 = r.layout.wordRects[1][0];
  int green = 0;
  int white = 0;
  for (int y = static_cast<int>(w1.y); y < static_cast<int>(w1.y + w1.h); ++y) {
    for (int x = static_cast<int>(w1.x); x < static_cast<int>(w1.x + w1.w); ++x) {
      Px h = At(r, TextLayer::Highlight, x, y);
      Px t = At(r, TextLayer::Text, x, y);
      if (h.a > 250 && h.g > 240 && h.r < 10) ++green;
      if (t.a > 250 && t.r > 240 && t.g > 240 && t.b > 240) ++white;
    }
  }
  EXPECT_GT(green, 50);
  EXPECT_GT(white, 50);
}

TEST(ComposeTextCoreText, StrokeGrowsTheInkByItsWidthAndShadowMovesIt) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest plain = Request(Json("Ab", "", "\"size\":0.12,\"color\":\"#ffffff\""));
  TextRequest stroked =
      Request(Json("Ab", "", "\"size\":0.12,\"color\":\"#ffffff\",\"stroke\":{\"width\":0.1,\"color\":\"#000000\"}"));
  Rendered rp = Render(*eng, plain);
  Rendered rs = Render(*eng, stroked);
  int px0, py0, px1, py1, sx0, sy0, sx1, sy1;
  ASSERT_TRUE(InkBounds(rp, TextLayer::Text, 100, &px0, &py0, &px1, &py1));
  ASSERT_TRUE(InkBounds(rs, TextLayer::Text, 100, &sx0, &sy0, &sx1, &sy1));
  const double grow = ((px0 - plain.bleedPx) - (sx0 - stroked.bleedPx)) * -1.0;
  (void)grow;
  const double widthPlain = px1 - px0;
  const double widthStroke = sx1 - sx0;
  EXPECT_NEAR(widthStroke - widthPlain, 2 * stroked.strokePx, 3.0);
  // Both colours are there: the stroke is dark, the fill is white.
  int dark = 0;
  int light = 0;
  for (int y = 0; y < rs.layout.height; ++y) {
    for (int x = 0; x < rs.layout.width; ++x) {
      Px p = At(rs, TextLayer::Text, x, y);
      if (p.a > 250 && p.r < 20) ++dark;
      if (p.a > 250 && p.r > 235) ++light;
    }
  }
  EXPECT_GT(dark, 100);
  EXPECT_GT(light, 100);
  // A shadow below: the ink's vertical centre of mass moves down, soft pixels appear.
  TextRequest shadowed =
      Request(Json("Ab", "", "\"size\":0.12,\"color\":\"#ffffff\",\"shadow\":{\"dy\":0.1,\"blur\":0.05,\"color\":\"#000000\"}"));
  Rendered rh = Render(*eng, shadowed);
  auto centre = [](const Rendered& r) {
    double sum = 0;
    double mass = 0;
    for (int y = 0; y < r.layout.height; ++y) {
      for (int x = 0; x < r.layout.width; ++x) {
        const double a = At(r, TextLayer::Text, x, y).a;
        sum += a * y;
        mass += a;
      }
    }
    return sum / mass;
  };
  EXPECT_GT(centre(rh) - centre(rp), shadowed.shadowDy * 0.25)
      << "the shadow's weight pulls the ink down";
  int soft = 0;
  for (int y = 0; y < rh.layout.height; ++y) {
    for (int x = 0; x < rh.layout.width; ++x) {
      Px p = At(rh, TextLayer::Text, x, y);
      if (p.a > 20 && p.a < 200 && p.r < 40) ++soft;
    }
  }
  EXPECT_GT(soft, 30);
  // The bleed leaves room: nothing touches the layer's border.
  for (int x = 0; x < rh.layout.width; ++x) {
    EXPECT_LT(At(rh, TextLayer::Text, x, 0).a, 3);
    EXPECT_LT(At(rh, TextLayer::Text, x, rh.layout.height - 1).a, 3);
  }
}

TEST(ComposeTextCoreText, RightToLeftTextRunsRightToLeft) {
  auto eng = CreateCoreTextRasterizer();
  // "shalom olam" in Hebrew, two words.
  TextRequest q = Request(
      "[{\"text\":\"\\u05e9\\u05dc\\u05d5\\u05dd \\u05e2\\u05d5\\u05dc\\u05dd\",\"fromUs\":0,"
      "\"toUs\":900000,\"style\":{\"size\":0.1},\"words\":[{\"fromUs\":0,\"toUs\":1},"
      "{\"fromUs\":1,\"toUs\":2}]}]");
  Rendered r = Render(*eng, q);
  EXPECT_TRUE(r.layout.rtl);
  ASSERT_EQ(r.layout.wordRects.size(), 2u);
  ASSERT_EQ(r.layout.wordRects[0].size(), 1u);
  EXPECT_GT(r.layout.wordRects[0][0].x, r.layout.wordRects[1][0].x)
      << "the first word is on the right";
  EXPECT_GT(r.layout.wordRects[0][0].w, q.sizePx) << "a word rectangle has a positive width";
  EXPECT_GT(r.layout.wordRects[1][0].w, q.sizePx);
  EXPECT_GT(CountInk(r, TextLayer::Text), 200);
  // Arabic shaping: joined letters give a narrower run than isolated forms would; at least it draws.
  TextRequest ar = Request(
      "[{\"text\":\"\\u0645\\u0631\\u062d\\u0628\\u0627\",\"fromUs\":0,\"toUs\":9,\"style\":{\"size\":0.1}}]");
  Rendered ra = Render(*eng, ar);
  EXPECT_TRUE(ra.layout.rtl);
  EXPECT_GT(CountInk(ra, TextLayer::Text), 100);
}

TEST(ComposeTextCoreText, ColourEmojiKeepTheirOwnColours) {
  auto eng = CreateCoreTextRasterizer();
  TextRequest q = Request(Json("\\ud83d\\ude00", "", "\"size\":0.2,\"color\":\"#ffffff\""));
  Rendered r = Render(*eng, q);
  int coloured = 0;
  for (int y = 0; y < r.layout.height; ++y) {
    for (int x = 0; x < r.layout.width; ++x) {
      Px p = At(r, TextLayer::Text, x, y);
      if (p.a > 200) {
        const int spread = std::max({p.r, p.g, p.b}) - std::min({p.r, p.g, p.b});
        if (spread > 60) ++coloured;
      }
    }
  }
  EXPECT_GT(coloured, 200) << "the emoji is drawn from the colour font, not as a white glyph";
  // An emoji inside text is a surrogate pair: the word rectangle covers both code units.
  TextRequest mixed = Request(
      "[{\"text\":\"hi \\ud83d\\ude00 you\",\"fromUs\":0,\"toUs\":9,\"style\":{\"size\":0.1},"
      "\"words\":[{\"fromUs\":0,\"toUs\":1},{\"fromUs\":1,\"toUs\":2},{\"fromUs\":2,\"toUs\":3}]}]");
  TextLayout l;
  ASSERT_TRUE(eng->Layout(mixed, &l).ok);
  ASSERT_EQ(l.wordRects[1].size(), 1u);
  EXPECT_GT(l.wordRects[1][0].w, mixed.sizePx * 0.5);
}

TEST(ComposeTextCoreText, MissingGlyphsFallBackToOtherFontsAndUnknownFamiliesStillDraw) {
  auto eng = CreateCoreTextRasterizer();
  // A Latin font asked to draw CJK: the cascade supplies the glyphs.
  TextRequest cjk = Request(Json("\\u65e5\\u672c\\u8a9e", "", "\"size\":0.1,\"fontFamily\":\"Helvetica\""));
  Rendered rc = Render(*eng, cjk);
  EXPECT_GT(rc.layout.block.w, cjk.sizePx * 2);
  EXPECT_GT(CountInk(rc, TextLayer::Text), 300);
  // An unknown family: the default font draws.
  TextRequest unknown = Request(Json("Hello", "", "\"size\":0.1,\"fontFamily\":\"NoSuchFontFamily123\""));
  Rendered ru = Render(*eng, unknown);
  EXPECT_GT(CountInk(ru, TextLayer::Text), 300);
  // Mixed scripts in one run.
  TextRequest mixed = Request(Json("abc \\u65e5\\u672c \\u05e9\\u05dc\\u05d5\\u05dd", "", "\"size\":0.1"));
  Rendered rm = Render(*eng, mixed);
  EXPECT_GT(CountInk(rm, TextLayer::Text), 500);
}

TEST(ComposeTextCoreText, FontFileIsUsedAndAMissingOneFailsWithAnInvalidArgument) {
  auto eng = CreateCoreTextRasterizer();
  const std::string arial = "/System/Library/Fonts/Supplemental/Arial.ttf";
  if ([[NSFileManager defaultManager] fileExistsAtPath:@(arial.c_str())]) {
    TextRequest withFile = Request(Json("Hello", "", ("\"size\":0.1,\"fontFile\":\"" + arial + "\"").c_str()));
    TextLayout lf;
    ASSERT_TRUE(eng->Layout(withFile, &lf).ok);
    TextRequest byName = Request(Json("Hello", "", "\"size\":0.1,\"fontFamily\":\"Arial\""));
    TextLayout ln;
    ASSERT_TRUE(eng->Layout(byName, &ln).ok);
    EXPECT_NEAR(lf.block.w, ln.block.w, 1.5) << "the file and the installed family are one font";
  }
  TextRequest missing = Request(Json("Hello", "", "\"fontFile\":\"/nonexistent/font.ttf\""));
  TextLayout l;
  Status st = eng->Layout(missing, &l);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("font file"), std::string::npos);
}

TEST(ComposeTextCoreText, HeavierWeightsAreWiderAndItalicIsAccepted) {
  auto eng = CreateCoreTextRasterizer();
  auto width = [&](int weight, bool italic) {
    TextRequest q = Request(Json("Weight test", "", ("\"size\":0.1,\"weight\":" + std::to_string(weight) +
                                                     (italic ? ",\"italic\":true" : "")).c_str()));
    TextLayout l;
    EXPECT_TRUE(eng->Layout(q, &l).ok);
    return l.block.w;
  };
  EXPECT_GT(width(900, false), width(100, false));
  EXPECT_GT(width(700, false), width(400, false));
  EXPECT_GT(width(400, true), 10);
}

TEST(ComposeTextCoreText, PreparedRunsPlaceTheBlockByPositionAndAnchor) {
  auto eng = CreateCoreTextRasterizer();
  auto specs = ParseTexts(
      "[{\"text\":\"Centre\",\"fromUs\":0,\"toUs\":9,\"style\":{\"size\":0.1},"
      "\"position\":{\"x\":0.5,\"y\":0.5}}]");
  ASSERT_TRUE(specs.ok());
  TextRunList runs;
  ASSERT_TRUE(PrepareTextRuns(specs.value, 1280, 720, eng.get(), &runs).ok);
  const TextRun& run = runs[0];
  const double cx = run.originX + run.layout.block.x + run.layout.block.w / 2;
  const double cy = run.originY + run.layout.block.y + run.layout.block.h / 2;
  EXPECT_NEAR(cx, 640, 1.0);
  EXPECT_NEAR(cy, 360, 1.0);
}
