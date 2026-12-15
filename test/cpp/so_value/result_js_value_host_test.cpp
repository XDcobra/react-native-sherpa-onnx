#include <gtest/gtest.h>

#include <limits>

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

TEST(PackedResults, SttTimelinesAndGeneratedAudioMoveWithoutCopies) {
  using namespace sherpaonnx;
  for (size_t n : {0, 1, 65536}) {
    SttRecognitionResult result;
    result.timestampsUs.resize(n, 4294967297LL);
    result.durationsUs.resize(n, 16777217);
    const auto* times = result.timestampsUs.data();
    const auto* durations = result.durationsUs.data();
    auto offline = BuildSttRecognitionJsValue(std::move(result));
    EXPECT_EQ(offline.CountNodes(), 8u);
    EXPECT_EQ(offline.Find("timestampsUs")->AsInt64Array().data(), times);
    EXPECT_EQ(offline.Find("durationsUs")->AsInt64Array().data(), durations);
    auto online = BuildOnlineSttResultJsValue({"", {}, std::vector<int64_t>(n), 4294967297LL});
    EXPECT_EQ(online.CountNodes(), 5u);
    EXPECT_EQ(online.Find("timestampsUs")->AsInt64Array().size(), n);
    EXPECT_EQ(online.Find("startTimeUs")->AsInt(), 4294967297LL);
    TtsWrapper::AudioResult audio{std::vector<float>(n), 22050, {}, {}};
    const auto* samples = audio.samples.data();
    auto generated = BuildTtsGeneratedJsValue(std::move(audio));
    if (n) {
      EXPECT_EQ(generated.CountNodes(), 3u);
      EXPECT_EQ(generated.Find("samples")->AsFloat32Array().data(), samples);
    } else {
      EXPECT_FALSE(generated.Find("success")->AsBool());
      EXPECT_EQ(generated.Find("samples"), nullptr);
    }
  }
}

TEST(TtsJsValue, InvalidRateAndBlankDiagnosticsUseDefaults) {
  auto bad = sherpaonnx::BuildTtsGeneratedJsValue({{1.f}, 0, " ", "\t"});
  EXPECT_EQ(bad.Find("errorCode")->AsString(), "TTS_EMPTY_OUTPUT");
  EXPECT_EQ(bad.Find("error")->AsString(), "TTS generated empty audio");
  EXPECT_EQ(bad.Find("sampleRate"), nullptr);
  auto info = sherpaonnx::BuildTtsInfoJsValue(0, 0, false, "");
  EXPECT_EQ(info.Find("modelType")->AsString(), "unknown");
}

TEST(AlignmentJsValue, OnlyValidRowsCountAndTimesAreFiniteAndOrdered) {
  using namespace sherpaonnx;
  const auto nan = std::numeric_limits<double>::quiet_NaN();
  auto result = BuildAlignmentResultValue(
      {{{" ", 1, 2}, {"x", -1, nan}, {"y", 2, 1}, {"", 2, 3}}, "estimated"}, "seg_off_1", "word");
  EXPECT_EQ(result.Find("segmentsWritten")->AsInt(), 2);
  const auto& rows = result.Find("segmentsToWrite")->AsArray();
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0].Find("start")->AsDouble(), 0);
  EXPECT_EQ(rows[0].Find("end")->AsDouble(), 0);
  EXPECT_EQ(rows[1].Find("end")->AsDouble(), 2);
  EXPECT_EQ(rows[1].Find("payload")->Find("timingMode")->AsString(), "estimated");
  auto ctc = BuildForcedCtcResultValue({{}, 0, {nan, 0}});
  EXPECT_EQ(ctc.Find("diagnostics")->Find("ctcBlankRatio"), nullptr);
}

TEST(ResultText, UnicodeWhiteSpaceIsBlankAndInvalidUtf8IsText) {
  using namespace sherpaonnx;
  EXPECT_FALSE(HasResultText("\t\n\v\f\r \xC2\x85\u00A0\u1680\u2000\u2001\u2002\u2003\u2004\u2005"
                             "\u2006\u2007\u2008\u2009\u200A\u2028\u2029\u202F\u205F\u3000"));
  for (const auto* blank : {"\u00A0", "\u3000"}) {
    EXPECT_FALSE(HasResultText(blank));
    EXPECT_EQ(SpeakerComputeErrorMessage(blank), "Speaker embedding compute failed");
    EXPECT_EQ(SpeakerComputeErrorCode(blank), "SPEAKER_EMBEDDING_COMPUTE_FAILED");
    auto feed = BuildDiarizationFeedJsValue({true, blank, blank, {}});
    EXPECT_EQ(feed.Find("error"), nullptr);
    EXPECT_EQ(feed.Find("errorCode"), nullptr);
    auto slice = BuildAlignmentResultValue({{{blank, 0, 1}}, "aligned"});
    EXPECT_TRUE(slice.Find("subtitles")->AsArray().empty());
  }
  for (const auto* text : {"\u200B", "\uFEFF", "\u00A0x\u3000", "😀", "\x80", "\xC0\xA0",
                           "\xE0\x82\xA0", "\xE3\x80", "\xE3\x80 ", "\xED\xA0\x80"}) {
    EXPECT_TRUE(HasResultText(text));
  }
}

TEST(AlignmentJsValue, UnknownTimingUsesRequestedModeAndKnownModesWin) {
  using namespace sherpaonnx;
  for (const auto* requested : {"estimated", "proportional", "accurate"}) {
    for (const auto* engine : {"", "future-mode"}) {
      auto written = BuildAlignmentResultValue({{{"a", 0, 1}}, engine}, "seg_off_1", "word", requested);
      const auto& row = written.Find("segmentsToWrite")->AsArray().at(0);
      EXPECT_EQ(row.Find("payload")->Find("timingMode")->AsString(), requested);
    }
  }
  EXPECT_EQ(AlignmentTimingMode("aligned", "estimated"), "accurate");
  EXPECT_EQ(AlignmentTimingMode("accurate", "proportional"), "accurate");
  EXPECT_EQ(AlignmentTimingMode("estimated", "accurate"), "estimated");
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
