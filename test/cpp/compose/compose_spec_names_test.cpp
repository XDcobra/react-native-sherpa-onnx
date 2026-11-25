// X-15: the composition wire speaks the public names and units — `color`, a layer's
// `sourceRect`, an integer `z`, and the canvas blur as a fraction of its shorter side.
#include <string>

#include <gtest/gtest.h>

#include "compose/BlurPlan.h"
#include "compose/CompositionSpec.h"
#include "compose/SceneBuilder.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

std::string Layer(const std::string& extra) {
  return std::string(
             R"({"sources":[{"image":"/a.png"}],"layers":[{"source":1,"fromUs":0,"toUs":9,"cx":0.5,"cy":0.5,"w":0.5)") +
         extra + "}]}";
}

}  // namespace

TEST(ComposeSpecNames, LayerSourceRectIsRead) {
  CompositionSpec spec;
  Status st = ParseCompositionJson(Layer(R"(,"sourceRect":[0.1,0.2,0.5,0.6])"), &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(spec.layers.size(), 1u);
  ASSERT_TRUE(spec.layers[0].layer.crop.has_value());
  EXPECT_DOUBLE_EQ(spec.layers[0].layer.crop->x, 0.1);
  EXPECT_DOUBLE_EQ(spec.layers[0].layer.crop->h, 0.6);
  st = ParseCompositionJson(Layer(R"(,"sourceRect":[0.1,0.2])"), &spec);
  ASSERT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("sourceRect"), std::string::npos) << st.errorMessage;
}

TEST(ComposeSpecNames, LayerZMustBeAnInteger) {
  CompositionSpec spec;
  Status st = ParseCompositionJson(Layer(R"(,"z":3)"), &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(spec.layers[0].layer.z, 3);
  st = ParseCompositionJson(Layer(R"(,"z":-2)"), &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(spec.layers[0].layer.z, -2);
  st = ParseCompositionJson(Layer(R"(,"z":1.5)"), &spec);
  ASSERT_FALSE(st.ok) << "z 1.5 was rounded";
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("layers[0].z must be an integer"), std::string::npos)
      << st.errorMessage;
}

TEST(ComposeSpecNames, ColorKeysAreRead) {
  CompositionSpec spec;
  Status st = ParseCompositionJson(
      R"({"sources":[],"color":{"dynamicRange":"keepHdr","luts":[]}})", &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(spec.colour.request.range, DynamicRange::KeepHdr);
  st = ParseCompositionJson(Layer(R"(,"color":{"override":{"curve":"log"}})"), &spec);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_TRUE(spec.layers[0].look.override.any());
}

TEST(ComposeSpecNames, CanvasBlurIsAFractionOfTheShorterSide) {
  CanvasSpec cv;
  cv.width = 1080;
  cv.height = 1920;
  cv.background = BackgroundKind::Blur;
  cv.blurRadius = 0.25 * 1080;  // the largest: 0.25 of the shorter side, in pixels on the wire
  EXPECT_TRUE(ValidateCanvas(cv).ok);
  cv.blurRadius = 0.25 * 1080 + 1;
  Status st = ValidateCanvas(cv);
  ASSERT_FALSE(st.ok);
  EXPECT_NE(st.errorMessage.find("0..0.25 of the canvas's shorter side"), std::string::npos)
      << st.errorMessage;
  // A large canvas blurs more than 256 px, and the plan still reaches a short kernel.
  cv.width = 16384;
  cv.height = 16384;
  cv.blurRadius = 0.25 * 16384;
  EXPECT_TRUE(ValidateCanvas(cv).ok);
  const BlurPlan p = PlanBlur(cv.width, cv.height, cv.blurRadius);
  EXPECT_LE(p.sigmaX, kBlurTargetSigma * 1.05);
  EXPECT_LE(p.tapsX, kBlurMaxTaps);
}
