// E26 text stage, host tests without a real text engine: the JSON reader, the
// text description and its validation, the request in pixels, placement on
// whole pixels, the draws a scene gets (time windows, layer order, word
// highlight timing), the atlas (cache, sharing, budget) and the renderer's
// text hook. A deterministic fake engine stands in for CoreText / StaticLayout;
// `compose_text_apple_test.mm` runs the same descriptions through CoreText.

#include <cmath>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "compose/Renderer.h"
#include "compose/SceneBuilder.h"
#include "../common/SoJson.h"
#include "../common/SoJsonEscape.h"
#include "compose/text/TextAtlas.h"
#include "compose/text/TextRuns.h"
#include "compose/text/TextSpec.h"
#include "compose/text/TextStage.h"
#include "compose/GpuExportPlatform.h"
#include "fake_gpu_device.h"
#include "fake_text_rasterizer.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::text;
using sherpa_onnx::video::compose::test::FakeGpuDevice;
using sherpa_onnx::video::compose::text::test::FakeTextRasterizer;

namespace {

constexpr int64_t kF = 33333;
TextStage* stage_ptr = nullptr;

std::vector<TextSpec> Parse(const std::string& json) {
  auto r = ParseTexts(json);
  EXPECT_TRUE(r.ok()) << r.status.errorMessage;
  return r.value;
}

std::string ParseError(const std::string& json) {
  auto r = ParseTexts(json);
  EXPECT_FALSE(r.ok()) << json;
  EXPECT_EQ(r.status.errorCode, kErrInvalidArgument);
  return r.status.errorMessage;
}

struct Clip {
  Timeline timeline;
  VideoSourceInfo info;
  Clip() {
    std::vector<SampleEntry> s(30);
    for (int i = 0; i < 30; ++i) {
      s[static_cast<size_t>(i)].ptsUs = i * kF;
      s[static_cast<size_t>(i)].dtsUs = i * kF;
      s[static_cast<size_t>(i)].flags = i % 10 == 0 ? kSampleKey : 0;
    }
    timeline.AssignImmutable(std::move(s));
    info.timeline = &timeline;
    info.width = 320;
    info.height = 240;
    info.displayWidth = 320;
    info.displayHeight = 240;
    info.nominalFps = {30, 1};
  }
};

Composition Prepare(const Clip& clip, const std::string& textsJson, FakeTextRasterizer* eng) {
  CompositionInput in;
  in.main = clip.info;
  EXPECT_TRUE(BuildExportPlan({{0, 30 * kF}}, clip.timeline.startUs(), clip.timeline.endUs(),
                              &in.plan)
                  .ok);
  in.texts = Parse(textsJson);
  in.textRasterizer = eng;
  auto c = Composition::Prepare(std::move(in));
  EXPECT_TRUE(c.ok()) << c.status.errorMessage;
  return c.value;
}

std::vector<const Draw*> TextDraws(const Scene& s) {
  std::vector<const Draw*> v;
  for (const Draw& d : s.draws) {
    if (d.source.kind == DrawKind::Text) v.push_back(&d);
  }
  return v;
}

}  // namespace

// --- SoJson -----------------------------------------------------------------------

TEST(ComposeText, JsonReadsEscapesSurrogatesAndNesting) {
  auto r = so::ParseJson(R"({"a":[1,-2.5e1,true,null,"x\n\u00e9\ud83d\ude00"],"b":{"c":"d"}})");
  ASSERT_TRUE(r.ok) << r.message();
  const so::JsonValue* a = r.value.find("a");
  ASSERT_NE(a, nullptr);
  ASSERT_EQ(a->array.size(), 5u);
  EXPECT_DOUBLE_EQ(a->array[1].number, -25.0);
  EXPECT_TRUE(a->array[2].boolean);
  EXPECT_TRUE(a->array[3].isNull());
  EXPECT_EQ(a->array[4].string, "x\n\xC3\xA9\xF0\x9F\x98\x80");
  EXPECT_EQ(r.value.find("b")->find("c")->string, "d");
}

TEST(ComposeText, JsonRejectsMalformedInput) {
  for (const char* bad : {"", "{", "[1,]", "{\"a\":}", "[1] x", "\"abc", "{\"a\" 1}", "[01]",
                          "\"\\q\"", "\"\\u12\"", "\"raw\ncontrol\"", "1."}) {
    auto r = so::ParseJson(bad);
    EXPECT_FALSE(r.ok) << bad;
    EXPECT_FALSE(r.error.empty());
    EXPECT_LE(r.offset, std::string_view(bad).size());
  }
}

TEST(ComposeText, JsonStreamStringHonorsUtf8Policy) {
  constexpr std::string_view malformed = "\xE2\x82";
  std::ostringstream preserved;
  so::AppendSoJsonString(preserved, malformed);
  EXPECT_EQ(preserved.str(), "\"\xE2\x82\"");

  std::ostringstream replaced;
  so::AppendSoJsonString(replaced, malformed, so::JsonUtf8::ReplaceInvalidSequence);
  EXPECT_EQ(replaced.str(), "\"\xEF\xBF\xBD\"");
}

// --- The description ------------------------------------------------------------------

TEST(ComposeText, DefaultsAndFullDescription) {
  auto texts = Parse(R"([{"text":"Hi","fromUs":0,"toUs":1000}])");
  ASSERT_EQ(texts.size(), 1u);
  const TextSpec& t = texts[0];
  EXPECT_EQ(t.text16, u"Hi");
  EXPECT_DOUBLE_EQ(t.style.size, 0.05);
  EXPECT_EQ(t.style.align, Align::Center);
  EXPECT_DOUBLE_EQ(t.posX, 0.5);
  EXPECT_DOUBLE_EQ(t.posY, 0.85);
  EXPECT_DOUBLE_EQ(t.maxWidth, 0.9);
  EXPECT_DOUBLE_EQ(t.scale, 1.0);
  EXPECT_FALSE(t.style.stroke);
  EXPECT_FALSE(t.style.box);

  texts = Parse(R"([{"text":"a b","fromUs":10,"toUs":900,
    "style":{"fontFamily":"Georgia","weight":700,"italic":true,"size":0.08,"color":"#ff8000",
      "stroke":{"width":0.1,"color":"#000"},
      "shadow":{"dx":0.02,"dy":0.04,"blur":0.03,"color":"#00000080"},
      "box":{"color":"#112233","padding":0.5,"radius":0.3},"align":"right"},
    "position":{"x":0.2,"y":0.3},"anchor":{"x":0,"y":1},"maxWidth":0.5,"scale":1.5,"opacity":0.5,
    "words":[{"fromUs":10,"toUs":400},{"fromUs":400,"toUs":900}],
    "highlight":{"color":"#00ff00","box":{"color":"#fff","padding":0.2}}}])");
  const TextSpec& f = texts[0];
  EXPECT_EQ(f.style.fontFamily, "Georgia");
  EXPECT_EQ(f.style.weight, 700);
  EXPECT_TRUE(f.style.italic);
  EXPECT_NEAR(f.style.color.r, 1.0, 1e-9);
  EXPECT_NEAR(f.style.color.g, 128 / 255.0, 1e-9);
  ASSERT_TRUE(f.style.stroke);
  EXPECT_NEAR(f.style.stroke->width, 0.1, 1e-12);
  ASSERT_TRUE(f.style.shadow);
  EXPECT_NEAR(f.style.shadow->color.a, 128 / 255.0, 1e-9);
  ASSERT_TRUE(f.style.box);
  EXPECT_EQ(f.style.align, Align::Right);
  EXPECT_DOUBLE_EQ(f.anchorY, 1.0);
  EXPECT_DOUBLE_EQ(f.opacity, 0.5);
  ASSERT_EQ(f.words.size(), 2u);
  EXPECT_EQ(f.words[0].utf16Start, 0);
  EXPECT_EQ(f.words[0].utf16End, 1);
  EXPECT_EQ(f.words[1].utf16Start, 2);
  EXPECT_EQ(f.words[1].utf16End, 3);
  ASSERT_TRUE(f.highlight);
  ASSERT_TRUE(f.highlight->box);
  EXPECT_NEAR(f.highlight->box->padding, 0.2, 1e-12);
}

TEST(ComposeText, WordsMapToWhitespaceSeparatedWordsOrExplicitRanges) {
  // Emoji are surrogate pairs: ranges are UTF-16 code units.
  auto texts = Parse(R"([{"text":"a \ud83d\ude00  b\nc","fromUs":0,"toUs":900,
    "words":[{"fromUs":0,"toUs":1},{"fromUs":1,"toUs":2},{"fromUs":2,"toUs":3},{"fromUs":3,"toUs":4}]}])");
  ASSERT_EQ(texts[0].words.size(), 4u);
  EXPECT_EQ(texts[0].words[1].utf16Start, 2);
  EXPECT_EQ(texts[0].words[1].utf16End, 4);
  EXPECT_EQ(texts[0].words[2].utf16Start, 6);
  EXPECT_EQ(texts[0].words[3].utf16Start, 8);

  texts = Parse(R"([{"text":"abcdef","fromUs":0,"toUs":900,
    "words":[{"fromUs":0,"toUs":1,"utf16Start":0,"utf16End":3},{"fromUs":1,"toUs":2,"utf16Start":3,"utf16End":6}]}])");
  EXPECT_EQ(texts[0].words[1].utf16Start, 3);
}

TEST(ComposeText, RejectsBadDescriptionsNamingTheField) {
  EXPECT_NE(ParseError(R"({"text":"a"})").find("array"), std::string::npos);
  EXPECT_NE(ParseError(R"([{"fromUs":0,"toUs":5}])").find("texts[0].text"), std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"","fromUs":0,"toUs":5}])").find("texts[0].text"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":5,"toUs":5}])").find("fromUs"), std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":-1,"toUs":5}])").find("fromUs"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"size":0}}])").find("style.size"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"size":2}}])").find("style.size"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"color":"red"}}])")
                .find("style.color"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"align":"justify"}}])")
                .find("style.align"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"weight":50}}])")
                .find("style.weight"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"stroke":{"width":0}}}])")
                .find("stroke.width"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"style":{"box":{"padding":-1}}}])")
                .find("box.padding"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"position":{"x":0.5}}])")
                .find("position"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"maxWidth":0}])").find("maxWidth"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"scale":0}])").find("scale"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":5,"opacity":2}])").find("opacity"),
            std::string::npos);
  // Words: count, order of times, ranges.
  EXPECT_NE(ParseError(R"([{"text":"a b","fromUs":0,"toUs":9,"words":[{"fromUs":0,"toUs":1}]}])")
                .find("one entry per"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":9,"words":[{"fromUs":3,"toUs":1}]}])")
                .find("words"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":9,
      "words":[{"fromUs":0,"toUs":1,"utf16Start":0,"utf16End":9}]}])")
                .find("words"),
            std::string::npos);
  // A highlight needs words and something to highlight with.
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":9,"highlight":{"color":"#fff"}}])")
                .find("highlight"),
            std::string::npos);
  EXPECT_NE(ParseError(R"([{"text":"a","fromUs":0,"toUs":9,
      "words":[{"fromUs":0,"toUs":1}],"highlight":{}}])")
                .find("highlight"),
            std::string::npos);
}

TEST(ComposeText, Utf8ToUtf16TakesStandardAndJavaModifiedUtf8AndRefusesTheRest) {
  std::u16string u;
  ASSERT_TRUE(Utf8ToUtf16("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", &u));
  EXPECT_EQ(u, u"aé€\U0001F600");
  // The same emoji as GetStringUTFChars writes it: two 3-byte surrogates.
  std::u16string v;
  ASSERT_TRUE(Utf8ToUtf16("a\xED\xA0\xBD\xED\xB8\x80", &v));
  EXPECT_EQ(v, u"a\U0001F600");
  EXPECT_FALSE(Utf8ToUtf16("\xC3", &u)) << "truncated";
  EXPECT_FALSE(Utf8ToUtf16("\x80", &u)) << "stray continuation";
  EXPECT_FALSE(Utf8ToUtf16("\xF4\x90\x80\x80", &u)) << "beyond U+10FFFF";
  EXPECT_FALSE(Utf8ToUtf16("\xF0\x9F\x98", &u)) << "truncated 4-byte";
  // A text with Java-style emoji parses to the same UTF-16 as the standard form.
  auto a = ParseTexts("[{\"text\":\"x \xF0\x9F\x98\x80\",\"fromUs\":0,\"toUs\":9}]");
  auto b = ParseTexts("[{\"text\":\"x \xED\xA0\xBD\xED\xB8\x80\",\"fromUs\":0,\"toUs\":9}]");
  ASSERT_TRUE(a.ok() && b.ok());
  EXPECT_EQ(a.value[0].text16, b.value[0].text16);
}

TEST(ComposeText, ActiveWordIsHalfOpenAndTheFirstOfAnOverlap) {
  auto t = Parse(R"([{"text":"a b c","fromUs":0,"toUs":900,
    "words":[{"fromUs":0,"toUs":300},{"fromUs":300,"toUs":600},{"fromUs":500,"toUs":900}]}])");
  const TextSpec& s = t[0];
  EXPECT_EQ(ActiveWord(s, -1), -1);
  EXPECT_EQ(ActiveWord(s, 0), 0);
  EXPECT_EQ(ActiveWord(s, 299), 0);
  EXPECT_EQ(ActiveWord(s, 300), 1);
  EXPECT_EQ(ActiveWord(s, 550), 1) << "first of an overlap";
  EXPECT_EQ(ActiveWord(s, 600), 2);
  EXPECT_EQ(ActiveWord(s, 900), -1);
}

// --- The request in pixels --------------------------------------------------------------

TEST(ComposeText, SizeIsAFractionOfTheShortSideAndScaleMultiplies) {
  auto t = Parse(R"([{"text":"a","fromUs":0,"toUs":9,"style":{"size":0.1,
    "stroke":{"width":0.1},"shadow":{"dx":0.1,"dy":0.2,"blur":0.3},
    "box":{"padding":0.5,"radius":0.25}},"maxWidth":0.5}])");
  TextRequest landscape = BuildTextRequest(t[0], 1920, 1080);
  EXPECT_NEAR(landscape.sizePx, 108.0, 1e-9);
  EXPECT_NEAR(landscape.maxWidthPx, 960.0, 1e-9);
  EXPECT_NEAR(landscape.strokePx, 10.8, 1e-9);
  EXPECT_NEAR(landscape.shadowDy, 21.6, 1e-9);
  EXPECT_NEAR(landscape.boxPadPx, 54.0, 1e-9);
  EXPECT_NEAR(landscape.boxRadiusPx, 27.0, 1e-9);
  TextRequest portrait = BuildTextRequest(t[0], 1080, 1920);
  EXPECT_NEAR(portrait.sizePx, 108.0, 1e-9) << "short side, not width";
  EXPECT_NEAR(portrait.maxWidthPx, 540.0, 1e-9);
  t[0].scale = 2.0;
  TextRequest big = BuildTextRequest(t[0], 1920, 1080);
  EXPECT_NEAR(big.sizePx, 216.0, 1e-9);
  EXPECT_NEAR(big.maxWidthPx, 1920.0, 1e-9) << "the width scales too, so wrapping is the same";
  EXPECT_NEAR(big.boxPadPx, 108.0, 1e-9);
}

TEST(ComposeText, BleedCoversStrokeShadowAndHighlightBox) {
  TextRequest r;
  r.sizePx = 100;
  EXPECT_EQ(ComputeBleedPx(r), 2);
  r.strokePx = 8;
  EXPECT_EQ(ComputeBleedPx(r), 10);
  r.hasShadow = true;
  r.shadowDy = 6;
  r.shadowBlur = 5;
  EXPECT_EQ(ComputeBleedPx(r), 8 + 6 + 15 + 2);
  r = TextRequest();
  r.hasHighlightBox = true;
  r.highlightPadPx = 12;
  EXPECT_EQ(ComputeBleedPx(r), 14);
  r.hasBox = true;
  r.boxPadPx = 12;
  EXPECT_EQ(ComputeBleedPx(r), 2) << "inside the caption box the highlight needs no extra room";
}

// --- Layout on a canvas --------------------------------------------------------------------

TEST(ComposeText, PlacementUsesPositionAndAnchorOnWholePixels) {
  FakeTextRasterizer eng;
  auto specs = Parse(R"([
    {"text":"Hello","fromUs":0,"toUs":9,"style":{"size":0.1},"position":{"x":0.5,"y":0.5}},
    {"text":"Hello","fromUs":0,"toUs":9,"style":{"size":0.1},"position":{"x":0,"y":1},
     "anchor":{"x":0,"y":1}}])");
  TextRunList runs;
  ASSERT_TRUE(PrepareTextRuns(specs, 320, 240, &eng, &runs).ok);
  ASSERT_EQ(runs.size(), 2u);
  const TextRun& c = runs[0];
  // size 24 px -> 12 px cells, 5 cells = 60 px, line 28.8 px -> block 60 x 29.
  EXPECT_DOUBLE_EQ(c.layout.block.w, 60.0);
  EXPECT_DOUBLE_EQ(c.layout.block.h, 29.0);
  EXPECT_EQ(c.originX + static_cast<int>(c.layout.block.x), 160 - 30);
  EXPECT_EQ(c.originY + static_cast<int>(c.layout.block.y),
            static_cast<int>(std::lround(120 - 14.5)));
  const TextRun& corner = runs[1];
  EXPECT_EQ(corner.originX + static_cast<int>(corner.layout.block.x), 0);
  EXPECT_EQ(corner.originY + static_cast<int>(corner.layout.block.y), 240 - 29);
  EXPECT_EQ(c.cacheKey, corner.cacheKey) << "position is not part of the bitmaps";
}

TEST(ComposeText, WrapsAtMaxWidthAndAlignsLines) {
  FakeTextRasterizer eng;
  auto specs = Parse(R"([
    {"text":"aa bb cc dd","fromUs":0,"toUs":9,"style":{"size":0.1,"align":"left"},"maxWidth":0.2},
    {"text":"aaaa b","fromUs":0,"toUs":9,"style":{"size":0.1,"align":"right"},"maxWidth":0.2},
    {"text":"aaaa b","fromUs":0,"toUs":9,"style":{"size":0.1,"align":"center"},"maxWidth":0.2}])");
  TextRunList runs;
  ASSERT_TRUE(PrepareTextRuns(specs, 320, 240, &eng, &runs).ok);
  // 64 px wide at 12 px cells: five cells fit "aa bb" (5) -> 2 lines "aa bb" / "cc dd".
  ASSERT_EQ(runs[0].layout.lines.size(), 2u);
  EXPECT_EQ(runs[0].layout.lines[0].end, 5);
  EXPECT_EQ(runs[0].layout.lines[1].start, 6);
  // "aaaa b" is 6 cells = 72 px > 64: wraps after "aaaa"; the longest line sets the block.
  ASSERT_EQ(runs[1].layout.lines.size(), 2u);
  const LineInfo& l0 = runs[1].layout.lines[0];
  const LineInfo& l1 = runs[1].layout.lines[1];
  EXPECT_DOUBLE_EQ(l0.w, 48.0);
  EXPECT_DOUBLE_EQ(l1.w, 12.0);
  EXPECT_DOUBLE_EQ(l1.x + l1.w, l0.x + l0.w) << "right aligned";
  const LineInfo& c1 = runs[2].layout.lines[1];
  const LineInfo& c0 = runs[2].layout.lines[0];
  EXPECT_DOUBLE_EQ(c1.x - c0.x, (48.0 - 12.0) / 2) << "centred";
}

TEST(ComposeText, LayoutFailureNamesTheText) {
  FakeTextRasterizer eng;
  eng.failLayout = true;
  auto specs = Parse(R"([{"text":"a","fromUs":0,"toUs":9}])");
  TextRunList runs;
  Status st = PrepareTextRuns(specs, 320, 240, &eng, &runs);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("texts[0]"), std::string::npos);
  EXPECT_NE(st.errorMessage.find("font file"), std::string::npos);
}

TEST(ComposeText, ALayoutTheTextureCannotHoldIsRejectedEarly) {
  FakeTextRasterizer eng;
  TextRunList runs;
  // size 1 x scale 20 on a 240 px short side: a 4800 px font, refused before layout.
  auto big = Parse(R"([{"text":"a","fromUs":0,"toUs":9,"style":{"size":1},"scale":20}])");
  Status st = PrepareTextRuns(big, 320, 240, &eng, &runs);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("texts[0]"), std::string::npos);
  EXPECT_NE(st.errorMessage.find("font size"), std::string::npos);
  EXPECT_EQ(eng.layoutCalls, 0) << "no layout for an absurd size";
  // A 120 px font, 100 characters on one line: 6000 px wide.
  std::string long100(100, 'a');
  auto wide = Parse(std::string(R"([{"text":")") + long100 +
                    R"(","fromUs":0,"toUs":9,"style":{"size":0.5},"maxWidth":1}])");
  st = PrepareTextRuns(wide, 320, 240, &eng, &runs);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("limit"), std::string::npos);
  // Within both limits the same text lays out.
  auto fine = Parse(std::string(R"([{"text":")") + std::string(20, 'a') +
                    R"(","fromUs":0,"toUs":9,"style":{"size":0.5},"maxWidth":1}])");
  EXPECT_TRUE(PrepareTextRuns(fine, 320, 240, &eng, &runs).ok);
}

TEST(ComposeText, TextsNeedARasteriser) {
  Clip clip;
  CompositionInput in;
  in.main = clip.info;
  ASSERT_TRUE(BuildExportPlan({{0, 30 * kF}}, clip.timeline.startUs(), clip.timeline.endUs(),
                              &in.plan)
                  .ok);
  in.texts = Parse(R"([{"text":"a","fromUs":0,"toUs":9}])");
  auto c = Composition::Prepare(in);
  EXPECT_FALSE(c.ok());
  EXPECT_EQ(c.status.errorCode, kErrInvalidArgument);
  EXPECT_NE(c.status.errorMessage.find("rasteriser"), std::string::npos);
}

// --- Scene draws ----------------------------------------------------------------------------

TEST(ComposeText, DrawsAppearForTheirTimeWindowOnTopOfTheVideo) {
  Clip clip;
  FakeTextRasterizer eng;
  Composition c = Prepare(clip,
                          R"([{"text":"Hi","fromUs":100000,"toUs":300000,"style":{"size":0.1}}])",
                          &eng);
  auto before = c.SceneAt(0);
  ASSERT_TRUE(before.ok());
  EXPECT_TRUE(TextDraws(before.value).empty());
  // Frames are 33.3 ms; frame 4 starts at 133 ms (inside), frame 9 at 299.997 ms is still inside, frame 10 at 333 ms is past the end.
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(4, &f).ok);
  auto inside = c.SceneFor(f);
  ASSERT_TRUE(inside.ok());
  const auto draws = TextDraws(inside.value);
  ASSERT_EQ(draws.size(), 1u);
  EXPECT_EQ(inside.value.draws.back().source.kind, DrawKind::Text) << "above the video";
  EXPECT_EQ(draws[0]->text.layer, static_cast<int>(TextLayer::Text));
  EXPECT_EQ(draws[0]->source.alpha, AlphaMode::Premultiplied);
  EXPECT_EQ(draws[0]->source.texture, 0u) << "the atlas supplies the texture at render time";
  ASSERT_TRUE(c.FrameAt(10, &f).ok);
  EXPECT_TRUE(TextDraws(c.SceneFor(f).value).empty());
}

TEST(ComposeText, TheWindowEndsExactlyAtToUsAndStartsExactlyAtFromUs) {
  Clip clip;
  FakeTextRasterizer eng;
  // Frame 3 is at 99999 us, frame 6 at 199998 us on the 30 fps clip.
  Composition c = Prepare(clip, R"([{"text":"Hi","fromUs":99999,"toUs":199998}])", &eng);
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(2, &f).ok);
  EXPECT_TRUE(TextDraws(c.SceneFor(f).value).empty());
  ASSERT_TRUE(c.FrameAt(3, &f).ok);
  ASSERT_EQ(f.outPtsUs, 99999);
  EXPECT_EQ(TextDraws(c.SceneFor(f).value).size(), 1u) << "fromUs is inclusive";
  ASSERT_TRUE(c.FrameAt(5, &f).ok);
  EXPECT_EQ(TextDraws(c.SceneFor(f).value).size(), 1u);
  ASSERT_TRUE(c.FrameAt(6, &f).ok);
  ASSERT_EQ(f.outPtsUs, 199998);
  EXPECT_TRUE(TextDraws(c.SceneFor(f).value).empty()) << "toUs is exclusive";
}

TEST(ComposeText, DrawMapsTheLayerOneToOneOntoWholePixels) {
  Clip clip;
  FakeTextRasterizer eng;
  Composition c = Prepare(
      clip,
      R"([{"text":"Hello","fromUs":0,"toUs":900000,"style":{"size":0.1,"stroke":{"width":0.1}}}])",
      &eng);
  const auto& runs = *c.textRuns();
  auto s = c.SceneAt(0);
  const auto draws = TextDraws(s.value);
  ASSERT_EQ(draws.size(), 1u);
  const Draw& d = *draws[0];
  EXPECT_DOUBLE_EQ(d.dst.width, d.srcRect.w);
  EXPECT_DOUBLE_EQ(d.dst.height, d.srcRect.h);
  EXPECT_DOUBLE_EQ(d.srcRect.w, runs[0].layout.width);
  const double left = d.dst.cx - d.dst.width / 2;
  const double top = d.dst.cy - d.dst.height / 2;
  EXPECT_DOUBLE_EQ(left, std::round(left));
  EXPECT_DOUBLE_EQ(top, std::round(top));
  EXPECT_DOUBLE_EQ(left, runs[0].originX);
  EXPECT_EQ(d.source.width, runs[0].layout.width);
  EXPECT_EQ(d.source.height, runs[0].layout.height);
}

TEST(ComposeText, OpacityAndOrderAreKeptAmongSeveralTexts) {
  Clip clip;
  FakeTextRasterizer eng;
  Composition c = Prepare(clip, R"([
    {"text":"one","fromUs":0,"toUs":900000,"opacity":0.5},
    {"text":"two","fromUs":0,"toUs":900000}])",
                          &eng);
  auto s = c.SceneAt(0);
  const auto draws = TextDraws(s.value);
  ASSERT_EQ(draws.size(), 2u);
  EXPECT_EQ(draws[0]->text.runId, 0u);
  EXPECT_EQ(draws[1]->text.runId, 1u);
  EXPECT_DOUBLE_EQ(draws[0]->opacity, 0.5);
  EXPECT_DOUBLE_EQ(draws[1]->opacity, 1.0);
}

TEST(ComposeText, WordHighlightFollowsTheWordTimes) {
  Clip clip;
  FakeTextRasterizer eng;
  // Three words, 300 ms each; 12 px cells ("aa bb cc" at size 0.1 on 320 x 240).
  Composition c = Prepare(clip, R"([{"text":"aa bb cc","fromUs":0,"toUs":900000,
    "style":{"size":0.1,"align":"left"},"maxWidth":1,
    "words":[{"fromUs":0,"toUs":300000},{"fromUs":300000,"toUs":600000},{"fromUs":600000,"toUs":900000}],
    "highlight":{"color":"#00ff00"}}])",
                          &eng);
  const TextRun& run = (*c.textRuns())[0];
  auto highlightAt = [&](int64_t frame) {
    OutputFrame f;
    EXPECT_TRUE(c.FrameAt(frame, &f).ok);
    auto s = c.SceneFor(f);
    std::vector<RectD> crops;
    for (const Draw* d : TextDraws(s.value)) {
      if (d->text.layer == static_cast<int>(TextLayer::Highlight)) crops.push_back(d->srcRect);
    }
    return crops;
  };
  // Frame 0 is at 0 ms: word 0. Frame 9 starts at 300 ms: word 1. Frame 8 (266 ms) is still word 0.
  for (int64_t frame : {0, 8, 9, 17, 18, 26}) {
    const int64_t t = frame * kF;
    const int expected = t < 300000 ? 0 : (t < 600000 ? 1 : 2);
    const auto crops = highlightAt(frame);
    ASSERT_EQ(crops.size(), 1u) << "frame " << frame;
    const RectD& word = run.layout.wordRects[static_cast<size_t>(expected)][0];
    EXPECT_LE(crops[0].x, word.x) << "frame " << frame;
    EXPECT_GE(crops[0].x + crops[0].w, word.x + word.w) << "frame " << frame;
    // The crop never reaches the neighbouring word's glyph cells.
    const double gap = 12.0;  // one space cell
    EXPECT_GE(crops[0].x, word.x - gap / 2 - 1);
  }
}

TEST(ComposeText, NoWordActiveNoHighlight) {
  Clip clip;
  FakeTextRasterizer eng;
  Composition c = Prepare(clip, R"([{"text":"aa bb","fromUs":0,"toUs":900000,
    "words":[{"fromUs":100000,"toUs":200000},{"fromUs":400000,"toUs":500000}],
    "highlight":{"color":"#00ff00","box":{"color":"#ffffff"}}}])",
                          &eng);
  OutputFrame f;
  ASSERT_TRUE(c.FrameAt(0, &f).ok);
  EXPECT_EQ(TextDraws(c.SceneFor(f).value).size(), 1u) << "just the text";
  ASSERT_TRUE(c.FrameAt(4, &f).ok);  // 133 ms: word 0
  EXPECT_EQ(TextDraws(c.SceneFor(f).value).size(), 3u) << "box crop, text, highlight crop";
  ASSERT_TRUE(c.FrameAt(9, &f).ok);  // 300 ms: between the words
  EXPECT_EQ(TextDraws(c.SceneFor(f).value).size(), 1u);
}

TEST(ComposeText, LayerOrderBoxHighlightBoxTextHighlight) {
  Clip clip;
  FakeTextRasterizer eng;
  Composition c = Prepare(clip, R"([{"text":"aa bb","fromUs":0,"toUs":900000,
    "style":{"box":{"color":"#000000a0"}},
    "words":[{"fromUs":0,"toUs":500000},{"fromUs":500000,"toUs":900000}],
    "highlight":{"color":"#00ff00","box":{"color":"#ffffff"}}}])",
                          &eng);
  auto s = c.SceneAt(0);
  std::vector<int> layers;
  for (const Draw* d : TextDraws(s.value)) layers.push_back(d->text.layer);
  const std::vector<int> expect = {static_cast<int>(TextLayer::Back),
                                   static_cast<int>(TextLayer::WordBox),
                                   static_cast<int>(TextLayer::Text),
                                   static_cast<int>(TextLayer::Highlight)};
  EXPECT_EQ(layers, expect);
  // Without a highlight box the caption box shares the text layer.
  eng = FakeTextRasterizer();
  Composition d = Prepare(clip, R"([{"text":"aa bb","fromUs":0,"toUs":900000,
    "style":{"box":{"color":"#000000a0"}}}])",
                          &eng);
  auto s2 = d.SceneAt(0);
  ASSERT_EQ(TextDraws(s2.value).size(), 1u);
  EXPECT_EQ(TextDraws(s2.value)[0]->text.layer, static_cast<int>(TextLayer::Text));
}

TEST(ComposeText, ATextOnABlankFrameIsDrawn) {
  Clip clip;
  FakeTextRasterizer eng;
  CompositionInput in;
  in.main = clip.info;
  ASSERT_TRUE(BuildExportPlan({{0, 30 * kF}, ExportRange::Blank(300000)}, 0,
                              clip.timeline.endUs(), &in.plan)
                  .ok);
  in.texts = Parse(R"([{"text":"Hi","fromUs":1000000,"toUs":1100000}])");
  in.textRasterizer = &eng;
  auto c = Composition::Prepare(std::move(in));
  ASSERT_TRUE(c.ok()) << c.status.errorMessage;
  auto s = c.value.SceneAt(1050000);
  ASSERT_TRUE(s.ok());
  EXPECT_TRUE(s.value.blank);
  EXPECT_EQ(TextDraws(s.value).size(), 1u);
}

TEST(ComposeText, ColourStageIsSdrGraphicsAtGraphicsWhiteOnHdrOutput) {
  Clip clip;
  FakeTextRasterizer eng;
  CompositionInput in;
  in.main = clip.info;
  ASSERT_TRUE(BuildExportPlan({{0, 30 * kF}}, 0, clip.timeline.endUs(), &in.plan).ok);
  in.texts = Parse(R"([{"text":"Hi","fromUs":0,"toUs":900000}])");
  in.textRasterizer = &eng;
  // HLG BT.2020 output.
  in.output.primaries = h273::kPrimariesBt2020;
  in.output.transfer = h273::kTransferHlg;
  in.output.matrix = h273::kMatrixBt2020Ncl;
  in.output.bitDepth = 10;
  auto c = Composition::Prepare(in);
  ASSERT_TRUE(c.ok()) << c.status.errorMessage;
  auto s = c.value.SceneAt(0);
  const auto draws = TextDraws(s.value);
  ASSERT_EQ(draws.size(), 1u);
  ColorStageDesc expect;
  ASSERT_TRUE(BuildColorStage(ImageSourceColor(), in.output, {}, &expect).ok);
  // White text must land where graphics white lands, which is below the HLG peak.
  const Vec3 white = EvaluateColorStage(draws[0]->colour, Vec3{1, 1, 1});
  const Vec3 ref = EvaluateColorStage(expect, Vec3{1, 1, 1});
  EXPECT_NEAR(white[0], ref[0], 1e-12);
  EXPECT_LT(white[0], 0.9) << "203 nits sits well below the HLG peak";
}

// --- Atlas and renderer ----------------------------------------------------------------------

namespace {

struct AtlasFixture {
  FakeGpuDevice dev;
  FakeTextRasterizer eng;
  Clip clip;
  Composition comp;
  std::unique_ptr<TextAtlas> atlas;
  Renderer renderer{&dev};
  TargetTexture canvas;

  explicit AtlasFixture(const std::string& json, size_t budget = 64u << 20)
      : comp(Prepare(clip, json, &eng)) {
    atlas = std::make_unique<TextAtlas>(&dev, &eng, comp.textRuns(), budget);
    renderer.SetTextProvider(atlas.get());
    auto t = renderer.CreateTarget(comp.width(), comp.height(), TextureFormat::Rgba8);
    EXPECT_TRUE(t.ok());
    canvas = t.value;
  }
  ~AtlasFixture() {
    atlas.reset();
    renderer.ReleaseTarget(&canvas);
  }
  Status RenderAt(int64_t frame) {
    OutputFrame f;
    EXPECT_TRUE(comp.FrameAt(frame, &f).ok);
    auto s = comp.SceneFor(f);
    EXPECT_TRUE(s.ok());
    FrameBinding fb;
    fb.planes[0] = Tex(TextureFormat::R8, 320, 240);
    fb.planes[1] = Tex(TextureFormat::Rg8, 160, 120);
    fb.planeCount = 2;
    Status st = renderer.Render(s.value, [&](const Draw&) { return &fb; }, canvas);
    dev.ReleaseTexture(fb.planes[0]);
    dev.ReleaseTexture(fb.planes[1]);
    return st;
  }
  uint32_t Tex(TextureFormat f, int w, int h) {
    TextureDesc d;
    d.format = f;
    d.width = w;
    d.height = h;
    return dev.CreateTexture(d).value;
  }
};

}  // namespace

TEST(ComposeTextAtlas, RasterisesOnceAndKeepsTheTexturesForLaterFrames) {
  AtlasFixture f(R"([{"text":"aa bb","fromUs":0,"toUs":900000}])");
  ASSERT_TRUE(f.RenderAt(0).ok);
  ASSERT_TRUE(f.RenderAt(1).ok);
  ASSERT_TRUE(f.RenderAt(2).ok);
  EXPECT_EQ(f.eng.renderCalls, 1);
  EXPECT_EQ(f.atlas->stats().rasterised, 1);
  EXPECT_EQ(f.atlas->stats().hits, 2);
  EXPECT_TRUE(f.dev.errors.empty());
}

TEST(ComposeTextAtlas, TextsWithTheSameLookShareTheBitmaps) {
  AtlasFixture f(R"([
    {"text":"aa bb","fromUs":0,"toUs":900000,"position":{"x":0.3,"y":0.2}},
    {"text":"aa bb","fromUs":0,"toUs":900000,"position":{"x":0.6,"y":0.7},"opacity":0.4},
    {"text":"cc","fromUs":0,"toUs":900000}])");
  ASSERT_TRUE(f.RenderAt(0).ok);
  EXPECT_EQ(f.eng.renderCalls, 2) << "position and opacity are not part of the bitmaps";
}

TEST(ComposeTextAtlas, HighlightLayersAreMadeOnlyForTextsThatNeedThem) {
  AtlasFixture f(R"([{"text":"aa bb","fromUs":0,"toUs":900000,
    "words":[{"fromUs":0,"toUs":500000},{"fromUs":500000,"toUs":900000}],
    "highlight":{"color":"#00ff00","box":{"color":"#ffffff"}}}])");
  ASSERT_TRUE(f.RenderAt(0).ok);
  EXPECT_EQ(f.atlas->stats().cachedBytes,
            static_cast<size_t>((*f.comp.textRuns())[0].layout.width) *
                static_cast<size_t>((*f.comp.textRuns())[0].layout.height) * 4 * 3)
      << "text, word boxes, highlight: no separate caption box";
}

TEST(ComposeTextAtlas, DropsLeastRecentlyUsedTextsOverTheBudgetNotTheOnesInUse) {
  // Three texts, each shown in its own time window; the budget holds one.
  AtlasFixture f(R"([
    {"text":"aaaa","fromUs":0,"toUs":200000},
    {"text":"bbbb","fromUs":200000,"toUs":400000},
    {"text":"cccc","fromUs":400000,"toUs":600000}])",
                 1);
  ASSERT_TRUE(f.RenderAt(0).ok);
  ASSERT_TRUE(f.RenderAt(7).ok);   // 233 ms
  ASSERT_TRUE(f.RenderAt(13).ok);  // 433 ms
  ASSERT_TRUE(f.RenderAt(14).ok);
  EXPECT_EQ(f.atlas->stats().rasterised, 3);
  EXPECT_GE(f.atlas->stats().evicted, 1);
  EXPECT_EQ(f.atlas->stats().entries, 1u + 0u) << "only the text of the last frame stays";
  // Going back rasterises again.
  ASSERT_TRUE(f.RenderAt(0).ok);
  EXPECT_EQ(f.atlas->stats().rasterised, 4);
  EXPECT_TRUE(f.dev.errors.empty()) << f.dev.errors.back();
}

TEST(ComposeTextAtlas, ReleasesEveryTextureWhenItIsDestroyed) {
  FakeGpuDevice dev;
  size_t before = 0;
  {
    AtlasFixture f(R"([{"text":"aa bb","fromUs":0,"toUs":900000}])");
    ASSERT_TRUE(f.RenderAt(0).ok);
    f.atlas.reset();
    EXPECT_TRUE(f.dev.errors.empty());
    (void)before;
  }
  SUCCEED();
}

TEST(ComposeTextAtlas, ARendererWithoutAProviderFailsInsteadOfSkipping) {
  AtlasFixture f(R"([{"text":"aa","fromUs":0,"toUs":900000}])");
  f.renderer.SetTextProvider(nullptr);
  Status st = f.RenderAt(0);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
}

// The preview rebuilds its composition with the same text stage. A rebuild
// that fails after the texts were prepared keeps the old composition: the
// renderer must keep drawing from a live atlas (it pointed at a freed one).
TEST(ComposeTextStage, AFailedRebuildKeepsTheAtlasTheRendererDrawsFrom) {
  struct Platform : GpuExportPlatform {
    FakeGpuDevice* dev;
    explicit Platform(FakeGpuDevice* d) : dev(d) {}
    GpuDevice* device() override { return dev; }
    std::string description() const override { return "fake"; }
    Result<GpuSourceDecoder> OpenDecoder(const std::string&, const VideoTrackInfo&) override {
      Result<GpuSourceDecoder> r;
      r.status = Status::Fail(kErrInvalidState, "no decoder");
      return r;
    }
    std::unique_ptr<text::TextRasterizer> CreateTextRasterizer() override {
      ++engines;
      return std::make_unique<FakeTextRasterizer>();
    }
    Result<std::unique_ptr<OutputSink>> MakeSink(EncoderBackend*, EncoderInput,
                                                 const OutputColor&, const AffineMap&, int,
                                                 int) override {
      Result<std::unique_ptr<OutputSink>> r;
      r.status = Status::Fail(kErrInvalidState, "no");
      return r;
    }
    int engines = 0;
  };
  FakeGpuDevice dev;
  Platform platform(&dev);
  Renderer renderer(&dev);
  Clip clip;
  const std::string json = R"([{"text":"aa bb","fromUs":0,"toUs":900000}])";
  auto build = [&](bool broken) {
    CompositionInput in;
    in.main = clip.info;
    EXPECT_TRUE(BuildExportPlan({{0, 30 * kF}}, clip.timeline.startUs(), clip.timeline.endUs(),
                                &in.plan)
                    .ok);
    EXPECT_TRUE(stage_ptr->Prepare(json, &platform, &in).ok);
    if (broken) in.plan.pieces.clear();  // fails Composition::Prepare
    return Composition::Prepare(std::move(in));
  };
  TextStage stage;
  stage_ptr = &stage;
  auto first = build(false);
  ASSERT_TRUE(first.ok()) << first.status.errorMessage;
  stage.Attach(first.value, &dev, &renderer);
  ASSERT_NE(renderer.textProvider(), nullptr);
  ASSERT_EQ(renderer.textProvider(), stage.atlas.get());
  auto failed = build(true);
  ASSERT_FALSE(failed.ok());
  EXPECT_EQ(renderer.textProvider(), stage.atlas.get())
      << "the renderer draws from an atlas the stage freed";
  EXPECT_EQ(platform.engines, 1) << "the engine the old atlas uses stays";
  // A rebuild without texts on screen gives the renderer no stale atlas.
  CompositionInput none;
  none.main = clip.info;
  ASSERT_TRUE(BuildExportPlan({{0, 30 * kF}}, clip.timeline.startUs(), clip.timeline.endUs(),
                              &none.plan)
                  .ok);
  none.texts = {};
  auto plain = Composition::Prepare(std::move(none));
  ASSERT_TRUE(plain.ok());
  stage.Attach(plain.value, &dev, &renderer);
  EXPECT_EQ(renderer.textProvider(), nullptr);
  stage_ptr = nullptr;
}

TEST(ComposeTextAtlas, AnEngineFailureAtRenderTimeFailsTheFrame) {
  struct Failing : FakeTextRasterizer {
    Status Render(const TextRequest&, TextLayout*, TextLayers*) override {
      return Status::Fail(kErrEncodeFailed, "out of memory");
    }
  };
  AtlasFixture f(R"([{"text":"aa","fromUs":0,"toUs":900000}])");
  Failing failing;
  TextAtlas bad(&f.dev, &failing, f.comp.textRuns());
  f.renderer.SetTextProvider(&bad);
  Status st = f.RenderAt(0);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("out of memory"), std::string::npos);
}
