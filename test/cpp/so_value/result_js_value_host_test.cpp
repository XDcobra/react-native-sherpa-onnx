#include <gtest/gtest.h>

#include "result_samples.h"

namespace {

class ResultJsValue : public testing::TestWithParam<result_test::Samples::value_type> {};

TEST_P(ResultJsValue, MatchesFrozenWire) {
  const auto& [name, value] = GetParam();
  const auto goldens = result_test::Goldens();
  ASSERT_TRUE(goldens.count(name)) << name;
  EXPECT_EQ(so_test::ExpectedSnapshot(value), goldens.at(name)) << name;
}

INSTANTIATE_TEST_SUITE_P(Modules, ResultJsValue, testing::ValuesIn(result_test::All()),
                         [](const auto& info) { return info.param.first; });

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

}  // namespace
