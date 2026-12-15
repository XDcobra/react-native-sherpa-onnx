#include <gtest/gtest.h>

#include "result_samples.h"

namespace {

class ResultJsValue : public testing::TestWithParam<result_test::Samples::value_type> {};

TEST_P(ResultJsValue, MatchesFrozenWire) {
  const auto& [name, value] = GetParam();
  const auto goldens = result_test::Goldens();
  ASSERT_TRUE(goldens.count(name)) << name;
  EXPECT_EQ(so_test::ExpectedSnapshot(value, /*wire=*/true), goldens.at(name)) << name;
}

INSTANTIATE_TEST_SUITE_P(Modules, ResultJsValue, testing::ValuesIn(result_test::All()),
                         [](const auto& info) { return info.param.first; });

TEST(DetectResult, EmptyCollectionsAndBlankDiagnosticsAreOmittedExceptModels) {
  sherpaonnx::SttDetectResult result;
  result.error = " \t";
  result.paths.encoder = " ";
  result.quantization = "\n";
  auto value = sherpaonnx::BuildDetectResultValue(result);
  EXPECT_EQ(value.CountNodes(), 6u);
  for (auto key : {"paths", "error", "quantization", "detectionSources", "languages", "qnn"}) {
    EXPECT_EQ(value.Find(key), nullptr) << key;
  }
  EXPECT_TRUE(value.Find("detectedModels")->AsArray().empty());
}

TEST(InitResult, NoPrivateFieldsAndOneNodePerScalar) {
  for (const auto& [name, value] : result_test::Init()) {
    EXPECT_EQ(value.Find("providerReport"), nullptr) << name;
    EXPECT_EQ(value.Find("embeddingDim"), nullptr) << name;
    EXPECT_EQ(value.Find("success") == nullptr, name.find("align_") == 0) << name;
  }
  EXPECT_EQ(sherpaonnx::BuildDiarizationInitJsValue({}).CountNodes(), 5u);
  EXPECT_EQ(sherpaonnx::BuildAlignmentInitJsValue({}, {}, "id").CountNodes(), 3u);
}

TEST(SlidJsValue, DistributionAndTiesFollowFirstAppearance) {
  auto value = sherpaonnx::BuildSlidLabelsJsValue(
      {{0, 1, 0, "fr"}, {1, 2, 0, "fr"}, {2, 5, 0, "en"}, {5, 6, 0, "fr"}}, 1000);
  EXPECT_EQ(value.Find("dominantLanguage")->AsString(), "fr");
  EXPECT_EQ(value.Find("switches")->AsArray().size(), 3u);
  const auto& distribution = value.Find("distribution")->AsMap();
  ASSERT_EQ(distribution.size(), 2u);
  EXPECT_EQ(distribution[0].first, "fr");
  EXPECT_EQ(distribution[1].first, "en");
}

TEST(PackedResults, OneNodePerVectorRegardlessOfLength) {
  using namespace sherpaonnx;
  for (int dim : {0, 192, 512}) {
    auto speaker = BuildSpeakerEmbeddingJsValue(std::vector<float>(dim));
    EXPECT_EQ(speaker.CountNodes(), 2u);
    EXPECT_EQ(speaker.Find("embedding")->AsFloat32Array().size(), dim);
    auto enrolled = BuildSpeakerManagerAddJsValue(dim > 0, std::vector<float>(2 * dim));
    EXPECT_EQ(enrolled.CountNodes(), 3u);
    EXPECT_EQ(enrolled.Find("embeddings")->AsFloat32Array().size(), 2 * dim);
    auto rows = BuildDiarizationClusterEmbeddingsJsValue(
        std::vector<DiarizationClusterEmbeddingDto>(128, {1, std::vector<float>(dim)}));
    EXPECT_EQ(rows.CountNodes(), 1u + 128 * 3);
    for (const auto& row : rows.AsArray()) {
      EXPECT_EQ(row.Find("embedding")->AsFloat32Array().size(), dim);
    }
  }
  DiarizationProcessResult result;
  result.speakersPerFrame.resize(65536, 2);
  for (auto rate : {std::optional<int32_t>{}, std::optional<int32_t>{16000}}) {
    auto out = BuildDiarizationProcessJsValue(result, rate);
    EXPECT_EQ(out.CountNodes(), rate ? 7u : 6u);
    EXPECT_EQ(out.Find("speakersPerFrame")->AsInt32Array(), result.speakersPerFrame);
  }
}

TEST(SpeakerEmbeddingJsValue, BlankComputeDiagnosticsUseDefaults) {
  using namespace sherpaonnx;
  for (const auto* blank : {"", " \t\n\r\f\v"}) {
    EXPECT_EQ(SpeakerComputeErrorMessage(blank), "Speaker embedding compute failed");
    EXPECT_EQ(SpeakerComputeErrorCode(blank), "SPEAKER_EMBEDDING_COMPUTE_FAILED");
  }
  EXPECT_EQ(SpeakerComputeErrorMessage(" failed "), " failed ");
  EXPECT_EQ(SpeakerComputeErrorCode("SPEAKER_EMBEDDING_CANCELLED"), "SPEAKER_EMBEDDING_CANCELLED");
}

TEST(DiarizationJsValue, OmitUnavailableConfidenceAndBlankErrors) {
  auto rows = sherpaonnx::BuildDiarizationSegmentsJsValue({{0.f, 1.f, 0, -1.5f}});
  EXPECT_EQ(rows.AsArray()[0].Find("confidence"), nullptr);
  auto feed = sherpaonnx::BuildDiarizationFeedJsValue({true, " ", "\t", {}});
  EXPECT_EQ(feed.Find("error"), nullptr);
  EXPECT_EQ(feed.Find("errorCode"), nullptr);
}

}  // namespace
