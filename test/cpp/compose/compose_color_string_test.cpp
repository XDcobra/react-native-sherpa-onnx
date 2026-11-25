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
