// The one path <-> string-map conversion of every detect result type
// (jni/model_detect/common/sherpa-onnx-model-path-fill.h). The Android wrappers hand the map to
// Kotlin, iOS and the custom init read it back, so a path that the conversion drops is lost on
// every platform. Each type's key table is exercised key by key: a path added to a struct without
// a row fails the build (static_assert in the table), a row that only one direction knows fails
// here.

#include <gtest/gtest.h>

#include <map>
#include <set>
#include <string>

#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {
namespace {

template <typename P>
class ModelPathMapTest : public ::testing::Test {};

using PathTypes = ::testing::Types<
    SttModelPaths, TtsModelPaths, VadModelPaths, EnhancementModelPaths, SeparationModelPaths,
    SpeakerEmbeddingModelPaths, DiarizationModelPaths, PunctuationModelPaths,
    AlignmentModelPaths, OcrModelPaths, LanguageIdModelPaths, KwsModelPaths,
    AudioTaggingModelPaths, OnlineSttModelPaths>;
TYPED_TEST_SUITE(ModelPathMapTest, PathTypes);

TYPED_TEST(ModelPathMapTest, EveryKeyIsUniqueAndNonEmpty) {
  std::set<std::string> keys;
  for (const PathField<TypeParam>& f : ModelPathFields<TypeParam>()) {
    ASSERT_NE(f.key, nullptr);
    EXPECT_FALSE(std::string(f.key).empty());
    EXPECT_TRUE(keys.insert(f.key).second) << "duplicate key " << f.key;
  }
  EXPECT_FALSE(keys.empty());
}

TYPED_TEST(ModelPathMapTest, EveryKeyRoundTripsAlone) {
  for (const PathField<TypeParam>& f : ModelPathFields<TypeParam>()) {
    const std::map<std::string, std::string> one{{f.key, std::string("/m/") + f.key}};
    TypeParam paths;
    FillModelPathsFromStringMap(one, paths);
    EXPECT_EQ(f.ref(paths), std::string("/m/") + f.key) << "fill drops " << f.key;
    EXPECT_EQ(ModelPathsToStringMap(paths), one) << "to-map drops or adds beside " << f.key;
  }
}

TYPED_TEST(ModelPathMapTest, AllKeysTogetherRoundTripWithoutMixingFields) {
  std::map<std::string, std::string> all;
  for (const PathField<TypeParam>& f : ModelPathFields<TypeParam>()) {
    all[f.key] = std::string("/m/") + f.key;
  }
  TypeParam paths;
  FillModelPathsFromStringMap(all, paths);
  // Every field holds its own value: no two keys share a field.
  std::set<const std::string*> fields;
  for (const PathField<TypeParam>& f : ModelPathFields<TypeParam>()) {
    EXPECT_TRUE(fields.insert(&f.ref(paths)).second) << "two keys share a field: " << f.key;
    EXPECT_FALSE(f.ref(paths).empty()) << f.key;
  }
  EXPECT_EQ(ModelPathsToStringMap(paths), all);
}

TYPED_TEST(ModelPathMapTest, EmptyPathsAreOmittedAndEmptyValuesAreIgnored) {
  EXPECT_TRUE(ModelPathsToStringMap(TypeParam{}).empty());
  const PathField<TypeParam>& first = *ModelPathFields<TypeParam>().begin();
  TypeParam paths;
  first.ref(paths) = "/kept";
  FillModelPathsFromStringMap({{first.key, ""}, {"no_such_key", "/x"}}, paths);
  EXPECT_EQ(first.ref(paths), "/kept");
  EXPECT_EQ(ModelPathsToStringMap(paths).size(), 1u);
}

// The named conversions the wrappers and bridges call are the generic ones.
TEST(ModelPathMapNamedFunctions, AreTheGenericConversion) {
  SttModelPaths stt;
  stt.encoder = "/e";
  stt.qnn.joiner = "/j";
  EXPECT_EQ(SttModelPathsToStringMap(stt), ModelPathsToStringMap(stt));
  EXPECT_EQ(SttModelPathsToStringMap(stt).at("qnnJoiner"), "/j");
  TtsModelPaths tts;
  tts.voiceStyle = "/v";
  EXPECT_EQ(TtsModelPathsToStringMap(tts).at("voiceStyle"), "/v");
  VadModelPaths vad;
  FillVadModelPathsFromStringMap({{"model", "/m"}}, vad);
  EXPECT_EQ(vad.model, "/m");
  OnlineSttModelPaths online;
  FillOnlineSttModelPathsFromStringMap({{"qnnPredictor", "/p"}, {"bpeVocab", "/b"}}, online);
  EXPECT_EQ(online.qnn.predictor, "/p");
  EXPECT_EQ(online.bpeVocab, "/b");
}

// A custom OCR init without a modelDir works from the folder of its anchor file, else of any path.
TEST(OcrModelDirFromPathsTest, PrefersTheAnchorFilesThenAnyPath) {
  OcrModelPaths paths;
  EXPECT_EQ(OcrModelDirFromPaths(paths), "");
  paths.cls = "/other/cls.onnx";
  EXPECT_EQ(OcrModelDirFromPaths(paths), "/other");
  paths.rec = "/rec/rec.onnx";
  EXPECT_EQ(OcrModelDirFromPaths(paths), "/rec");
  paths.det = "/det/det.onnx";
  EXPECT_EQ(OcrModelDirFromPaths(paths), "/det");
}

}  // namespace
}  // namespace sherpaonnx
