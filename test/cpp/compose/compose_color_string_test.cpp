// The one colour grammar (X-15): `ParseColorString` on the vector table jest reads too,
// and the fields that take a colour string natively (texts, layer borders).
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "compose/ColorString.h"
#include "compose/CompositionSpec.h"
#include "compose/text/MiniJson.h"
#include "compose/text/TextSpec.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

text::JsonValue LoadTable() {
  std::ifstream in("test/fixtures/color/color_strings.json");
  std::stringstream ss;
  ss << in.rdbuf();
  auto r = text::ParseJson(ss.str());
  EXPECT_TRUE(r.ok()) << "test/fixtures/color/color_strings.json (run from the repo root)";
  return r.value;
}

}  // namespace

TEST(ColorString, ValidStringsOfTheSharedTable) {
  const text::JsonValue t = LoadTable();
  const text::JsonValue* valid = t.find("valid");
  ASSERT_NE(valid, nullptr);
  ASSERT_GE(valid->array.size(), 8u);
  for (const text::JsonValue& c : valid->array) {
    const std::string s = c.find("s")->string;
    const auto& want = c.find("rgba")->array;
    Rgba got;
    bool alpha = false;
    ASSERT_TRUE(ParseColorString(s, &got, &alpha)) << s;
    EXPECT_EQ(alpha, c.find("alpha")->boolean) << s;
    const double ch[4] = {got.r, got.g, got.b, got.a};
    for (int k = 0; k < 4; ++k) {
      EXPECT_NEAR(ch[k] * 255.0, want[k].number, 1e-9) << s << " channel " << k;
    }
  }
}

TEST(ColorString, InvalidStringsOfTheSharedTable) {
  const text::JsonValue t = LoadTable();
  const text::JsonValue* invalid = t.find("invalid");
  ASSERT_NE(invalid, nullptr);
  ASSERT_GE(invalid->array.size(), 8u);
  for (const text::JsonValue& c : invalid->array) {
    Rgba got;
    EXPECT_FALSE(ParseColorString(c.string, &got)) << "'" << c.string << "'";
  }
}

TEST(ColorString, TextsTakeEveryForm) {
  for (const char* col : {"#fff", "#fff8", "#ffffff", "#ffffff80"}) {
    const std::string json =
        std::string(R"([{"text":"a","fromUs":0,"toUs":9,"style":{"color":")") + col + R"("}}])";
    auto r = text::ParseTexts(json);
    EXPECT_TRUE(r.ok()) << col << ": " << r.status.errorMessage;
  }
  auto bad = text::ParseTexts(R"([{"text":"a","fromUs":0,"toUs":9,"style":{"color":"fff"}}])");
  ASSERT_FALSE(bad.ok());
  EXPECT_EQ(bad.status.errorCode, kErrInvalidArgument);
  EXPECT_NE(bad.status.errorMessage.find("'#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'"),
            std::string::npos)
      << bad.status.errorMessage;
}

TEST(ColorString, LayerBordersTakeEveryForm) {
  for (const char* col : {"#0f0", "#0f08", "#00ff00", "#00ff0080"}) {
    const std::string json = std::string(
                                 R"({"sources":[{"image":"/a.png"}],"layers":[{"source":1,"fromUs":0,"toUs":9,"cx":0.5,"cy":0.5,"w":0.5,"border":{"width":0.01,"color":")") +
                             col + R"("}}]})";
    CompositionSpec spec;
    Status st = ParseCompositionJson(json, &spec);
    ASSERT_TRUE(st.ok) << col << ": " << st.errorMessage;
    ASSERT_EQ(spec.layers.size(), 1u);
    EXPECT_NEAR(spec.layers[0].layer.borderColor.g, 1.0, 1e-9) << col;
  }
}

// X-16: the canvas background crosses as the caller's string next to the
// framing numbers; `ParseFraming` reads it with the one parser. A solid canvas
// has nothing to blend with: an alpha digit is refused.
TEST(ColorString, TheCanvasColourOfTheFramingWire) {
  const text::JsonValue t = LoadTable();
  for (const text::JsonValue& c : t.find("valid")->array) {
    FramingWire w;
    w.numbers = {64, 64, 2, 0, 2, 0.5, 0.5, 1, 0};
    w.canvasColor = c.find("s")->string;
    FramingSpec spec;
    Status st = ParseFraming(w, 1, &spec);
    if (c.find("alpha")->boolean) {
      ASSERT_FALSE(st.ok) << w.canvasColor;
      EXPECT_EQ(st.errorCode, kErrInvalidArgument);
      EXPECT_EQ(st.errorMessage, "canvas.background.color has no alpha: use '#rgb' or '#rrggbb'");
      continue;
    }
    ASSERT_TRUE(st.ok) << w.canvasColor << ": " << st.errorMessage;
    const auto& want = c.find("rgba")->array;
    EXPECT_NEAR(spec.canvas.color[0] * 255.0, want[0].number, 1e-9) << w.canvasColor;
    EXPECT_NEAR(spec.canvas.color[1] * 255.0, want[1].number, 1e-9) << w.canvasColor;
    EXPECT_NEAR(spec.canvas.color[2] * 255.0, want[2].number, 1e-9) << w.canvasColor;
  }
  for (const text::JsonValue& c : t.find("invalid")->array) {
    FramingWire w;
    w.numbers = {64, 64, 2, 0, 2, 0.5, 0.5, 1, 0};
    w.canvasColor = c.string;
    FramingSpec spec;
    Status st = ParseFraming(w, 1, &spec);
    ASSERT_FALSE(st.ok) << "'" << w.canvasColor << "'";
    EXPECT_EQ(st.errorMessage,
              "canvas.background.color must be '#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'");
  }
  // No background (kind 0): black; a blur (kind 1) takes no colour.
  FramingWire none;
  none.numbers = {64, 64, 0, 0, 2, 0.5, 0.5, 1, 0};
  FramingSpec spec;
  ASSERT_TRUE(ParseFraming(none, 1, &spec).ok);
  EXPECT_EQ(spec.canvas.background, BackgroundKind::Color);
  EXPECT_EQ(spec.canvas.color[0], 0.0);
  FramingWire blur;
  blur.numbers = {64, 64, 1, 4, 2, 0.5, 0.5, 1, 0};
  ASSERT_TRUE(ParseFraming(blur, 1, &spec).ok);
  EXPECT_EQ(spec.canvas.background, BackgroundKind::Blur);
}

// X-16: a border's colour is read natively only (no JS pre-check): one outside
// the grammar, or a border without one, is refused with the field's name.
TEST(ColorString, ALayerBorderNeedsAColourOfTheGrammar) {
  const std::string head =
      R"({"sources":[{"image":"/a.png"}],"layers":[{"source":1,"fromUs":0,"toUs":9,"cx":0.5,"cy":0.5,"w":0.5,"border":)";
  for (const char* border :
       {R"({"width":0.01,"color":"red"})", R"({"width":0.01,"color":"#ffffff0"})",
        R"({"width":0.01})", R"({"width":0.01,"color":7})"}) {
    CompositionSpec spec;
    Status st = ParseCompositionJson(head + border + "}]}", &spec);
    ASSERT_FALSE(st.ok) << border;
    EXPECT_EQ(st.errorCode, kErrInvalidArgument);
    EXPECT_EQ(st.errorMessage, "composition: layers[0].border.color must be '#rgb', '#rgba', "
                               "'#rrggbb' or '#rrggbbaa'")
        << border;
  }
}
