#include <gtest/gtest.h>

#include <stdexcept>
#include <utility>
#include <vector>

#include "separation/SeparationProgressThrottle.h"

namespace {

using Steps = std::vector<std::pair<int32_t, int32_t>>;

sherpaonnx::SeparationProgressFn Collect(Steps* out) {
  return [out](int32_t done, int32_t total) { out->emplace_back(done, total); };
}

}  // namespace

TEST(SeparationProgressThrottle, ForwardsEveryStepWhenThereAreFewChunks) {
  Steps steps;
  sherpaonnx::SeparationProgressThrottle t(Collect(&steps));
  for (int32_t i = 1; i <= 4; ++i) t.Report(i, 4);
  EXPECT_EQ(steps, (Steps{{1, 4}, {2, 4}, {3, 4}, {4, 4}}));
}

TEST(SeparationProgressThrottle, ThinsManyChunksToOnePerPercentAndKeepsTheLast) {
  Steps steps;
  sherpaonnx::SeparationProgressThrottle t(Collect(&steps));
  // Spleeter on a long input: thousands of 512-frame chunks.
  const int32_t total = 5000;
  for (int32_t i = 1; i <= total; ++i) t.Report(i, total);
  EXPECT_LE(steps.size(), 101u);
  EXPECT_GE(steps.size(), 90u);
  EXPECT_EQ(steps.back(), (std::pair<int32_t, int32_t>{total, total}));
  for (size_t i = 1; i < steps.size(); ++i) {
    EXPECT_GT(steps[i].first, steps[i - 1].first);
  }
}

TEST(SeparationProgressThrottle, ReportsTheLastStepOnlyOnce) {
  Steps steps;
  sherpaonnx::SeparationProgressThrottle t(Collect(&steps));
  t.Report(2, 2);
  t.Report(2, 2);
  EXPECT_EQ(steps.size(), 1u);
}

TEST(SeparationProgressThrottle, IgnoresInvalidTotalsAndClampsDone) {
  Steps steps;
  sherpaonnx::SeparationProgressThrottle t(Collect(&steps));
  t.Report(1, 0);
  t.Report(1, -3);
  EXPECT_TRUE(steps.empty());
  t.Report(-5, 10);
  t.Report(99, 10);
  EXPECT_EQ(steps, (Steps{{0, 10}, {10, 10}}));
}

TEST(SeparationProgressThrottle, SwallowsExceptionsOfTheSink) {
  sherpaonnx::SeparationProgressThrottle t(
      [](int32_t, int32_t) { throw std::runtime_error("boom"); });
  EXPECT_NO_THROW(t.Report(1, 2));
}

TEST(SeparationProgressThrottle, EmptySinkIsANoOp) {
  sherpaonnx::SeparationProgressThrottle t(nullptr);
  EXPECT_NO_THROW(t.Report(1, 2));
}

TEST(SeparationProgressThrottle, IgnoresStepsThatGoBackwards) {
  Steps steps;
  sherpaonnx::SeparationProgressThrottle t(Collect(&steps));
  t.Report(3, 4);
  t.Report(2, 4);
  t.Report(1, 4);
  t.Report(4, 4);
  EXPECT_EQ(steps, (Steps{{3, 4}, {4, 4}}));
}
