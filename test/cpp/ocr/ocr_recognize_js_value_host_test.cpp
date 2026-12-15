// The JS-facing result of a successful recognize (ocr/OcrRecognizeJsValue.h): its key sets per
// family, the always-present fields, and that the cost does not grow with the number of spans.
#include <gtest/gtest.h>

#include <algorithm>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "OcrRecognizeJsValue.h"
#include "OcrTypes.h"
#include "SoValue.h"

namespace {

using sherpa_onnx::ocr::BuildOcrRecognizeSuccessValue;
using sherpa_onnx::ocr::OcrContentFormat;
using sherpa_onnx::ocr::OcrElementKind;
using sherpa_onnx::ocr::OcrLayoutElement;
using sherpa_onnx::ocr::OcrResult;
using sherpa_onnx::ocr::OcrSpan;
using sherpa_onnx::ocr::SetOcrContent;

std::vector<std::string> Keys(const so::Value& map) {
  std::vector<std::string> keys;
  for (const auto& entry : map.AsMap()) keys.push_back(entry.first);
  std::sort(keys.begin(), keys.end());
  return keys;
}

// A stable JSON-like dump: both platform converters walk the Value in this order, so a golden
// string here is the shared definition of what each platform hands to JS.
void Dump(const so::Value& v, std::ostringstream& out) {
  switch (v.kind()) {
    case so::Value::Kind::Null:
      out << "null";
      break;
    case so::Value::Kind::Bool:
      out << (v.AsBool() ? "true" : "false");
      break;
    case so::Value::Kind::Int:
      out << v.AsInt();
      break;
    case so::Value::Kind::Double:
      out << v.AsDouble();
      break;
    case so::Value::Kind::String:
      out << '"' << v.AsString() << '"';
      break;
    case so::Value::Kind::Array: {
      out << '[';
      bool first = true;
      for (const auto& item : v.AsArray()) {
        if (!first) out << ',';
        first = false;
        Dump(item, out);
      }
      out << ']';
      break;
    }
    case so::Value::Kind::Map: {
      out << '{';
      bool first = true;
      for (const auto& entry : v.AsMap()) {
        if (!first) out << ',';
        first = false;
        out << '"' << entry.first << "\":";
        Dump(entry.second, out);
      }
      out << '}';
      break;
    }
  }
}

std::string DumpOf(const so::Value& v) {
  std::ostringstream out;
  Dump(v, out);
  return out.str();
}

OcrResult SpansOnly(size_t spans) {
  OcrResult result;
  result.text_utf8 = "hello";
  result.instruction_spec = "v1;family=ppocr";
  result.spans.resize(spans);
  for (size_t i = 0; i < spans; ++i) {
    result.spans[i].utf16_start = static_cast<int>(i);
    result.spans[i].utf16_end = static_cast<int>(i + 1);
  }
  return result;
}

}  // namespace

TEST(OcrRecognizeJsValue, PpocrKeysAreTheSameWithoutExtras) {
  const so::Value v = BuildOcrRecognizeSuccessValue("ppocr", SpansOnly(3));
  EXPECT_EQ(Keys(v), (std::vector<std::string>{"elements", "family", "instructionSpec", "raw",
                                                "spanCount"}));
  EXPECT_EQ(v.Find("family")->AsString(), "ppocr");
  EXPECT_EQ(v.Find("spanCount")->AsInt(), 3);
  EXPECT_EQ(v.Find("instructionSpec")->AsString(), "v1;family=ppocr");
  EXPECT_TRUE(v.Find("elements")->AsArray().empty());
  EXPECT_EQ(v.Find("stopReason"), nullptr);
  EXPECT_EQ(v.Find("content"), nullptr);
}

TEST(OcrRecognizeJsValue, InstructionSpecAndElementsAreAlwaysPresent) {
  OcrResult result;  // nothing recognized, no spec
  const so::Value v = BuildOcrRecognizeSuccessValue("doctr", std::move(result));
  ASSERT_NE(v.Find("instructionSpec"), nullptr);
  EXPECT_EQ(v.Find("instructionSpec")->AsString(), "");
  ASSERT_NE(v.Find("elements"), nullptr);
  EXPECT_EQ(v.Find("elements")->kind(), so::Value::Kind::Array);
  EXPECT_EQ(v.Find("spanCount")->AsInt(), 0);
}

TEST(OcrRecognizeJsValue, VlmFamiliesAddStopReasonAndComplete) {
  for (const char* family : {"doc_vlm", "nemotron_parse", "paddleocr_vl"}) {
    OcrResult result = SpansOnly(1);
    result.stop_reason = "eos";
    result.complete = false;
    result.raw_utf8 = "<doctag/>";
    const so::Value v = BuildOcrRecognizeSuccessValue(family, std::move(result));
    EXPECT_EQ(Keys(v), (std::vector<std::string>{"complete", "elements", "family",
                                                  "instructionSpec", "raw", "spanCount",
                                                  "stopReason"}))
        << family;
    EXPECT_EQ(v.Find("stopReason")->AsString(), "eos");
    EXPECT_FALSE(v.Find("complete")->AsBool());
    EXPECT_EQ(v.Find("raw")->AsString(), "<doctag/>");
  }
}

TEST(OcrRecognizeJsValue, ContentCarriesLanguageOnlyWhenSet) {
  OcrResult result = SpansOnly(0);
  SetOcrContent(result, OcrContentFormat::kLatex, "x^2");
  so::Value v = BuildOcrRecognizeSuccessValue("doc_vlm", std::move(result));
  const so::Value* content = v.Find("content");
  ASSERT_NE(content, nullptr);
  EXPECT_EQ(Keys(*content), (std::vector<std::string>{"format", "value"}));
  EXPECT_EQ(content->Find("format")->AsString(), "latex");

  SetOcrContent(result, OcrContentFormat::kCode, "int x;", "cpp");
  v = BuildOcrRecognizeSuccessValue("doc_vlm", std::move(result));
  content = v.Find("content");
  ASSERT_NE(content, nullptr);
  EXPECT_EQ(Keys(*content), (std::vector<std::string>{"format", "language", "value"}));
  EXPECT_EQ(content->Find("language")->AsString(), "cpp");
}

TEST(OcrRecognizeJsValue, ElementFieldsOnlyWhenPresent) {
  OcrResult result = SpansOnly(0);
  OcrLayoutElement plain;
  plain.kind = OcrElementKind::kText;
  plain.frame_index = 2;
  OcrLayoutElement rich;
  rich.kind = OcrElementKind::kText;
  rich.has_quad = true;
  for (int i = 0; i < 8; ++i) rich.quad.xy[i] = static_cast<float>(i) + 0.5f;
  rich.has_utf16 = true;
  rich.utf16_start = 4;
  rich.utf16_end = 9;
  rich.heading_level = 2;
  rich.checked = true;
  result.elements = {plain, rich};
  const so::Value v = BuildOcrRecognizeSuccessValue("doc_vlm", std::move(result));
  const auto& elements = v.Find("elements")->AsArray();
  ASSERT_EQ(elements.size(), 2u);
  EXPECT_EQ(Keys(elements[0]), (std::vector<std::string>{"frameIndex", "kind"}));
  EXPECT_EQ(elements[0].Find("frameIndex")->AsInt(), 2);
  EXPECT_EQ(Keys(elements[1]),
            (std::vector<std::string>{"checked", "frameIndex", "headingLevel", "kind", "quad",
                                       "utf16End", "utf16Start"}));
  ASSERT_EQ(elements[1].Find("quad")->AsArray().size(), 8u);
  EXPECT_DOUBLE_EQ(elements[1].Find("quad")->AsArray()[3].AsDouble(), 3.5);
  EXPECT_EQ(elements[1].Find("headingLevel")->AsInt(), 2);
  EXPECT_TRUE(elements[1].Find("checked")->AsBool());
}

TEST(OcrRecognizeJsValue, GoldenDumpIsTheSharedShape) {
  OcrResult result = SpansOnly(2);
  result.raw_utf8 = "r";
  result.stop_reason = "doctag_end";
  SetOcrContent(result, OcrContentFormat::kMarkdown, "# t");
  OcrLayoutElement el;
  el.kind = OcrElementKind::kText;
  el.frame_index = 1;
  el.has_utf16 = true;
  el.utf16_start = 0;
  el.utf16_end = 3;
  result.elements = {el};
  EXPECT_EQ(DumpOf(BuildOcrRecognizeSuccessValue("doc_vlm", std::move(result))),
            "{\"family\":\"doc_vlm\",\"spanCount\":2,\"raw\":\"r\","
            "\"instructionSpec\":\"v1;family=ppocr\",\"stopReason\":\"doctag_end\","
            "\"complete\":true,\"content\":{\"format\":\"markdown\",\"value\":\"# t\"},"
            "\"elements\":[{\"kind\":\"text\",\"frameIndex\":1,\"utf16Start\":0,"
            "\"utf16End\":3}]}");
}

// Spans stay in the text buffer: the bridge payload must not grow with them.
TEST(OcrRecognizeJsValue, NodeCountIsIndependentOfTheSpanCount) {
  const size_t few = BuildOcrRecognizeSuccessValue("ppocr", SpansOnly(1)).CountNodes();
  const size_t many = BuildOcrRecognizeSuccessValue("ppocr", SpansOnly(1000)).CountNodes();
  EXPECT_EQ(few, many);
  EXPECT_LE(many, 8u);
}

TEST(OcrRecognizeJsValue, NodeCountGrowsWithElementsOnly) {
  OcrResult result = SpansOnly(1000);
  const size_t base = BuildOcrRecognizeSuccessValue("ppocr", OcrResult(result)).CountNodes();
  OcrLayoutElement el;
  el.has_quad = true;
  result.elements.assign(10, el);
  // Per element: the map, kind, frameIndex, quad array and its 8 numbers.
  EXPECT_EQ(BuildOcrRecognizeSuccessValue("ppocr", OcrResult(result)).CountNodes(), base + 10 * (1 + 2 + 1 + 8));
}
