#include "PathInside.h"

#include <gtest/gtest.h>

using sherpaonnx::PathInside;

TEST(PathInside, CanonicalDescendants) {
  EXPECT_TRUE(PathInside("/app/docs", "/app/docs/file"));
  EXPECT_TRUE(PathInside("/app/docs", "/app/docs/sub/file"));
  EXPECT_TRUE(PathInside("/", "/file"));
}

TEST(PathInside, RejectsSiblingAndNonFilePaths) {
  EXPECT_FALSE(PathInside("/app/docs", "/app/docs-x/file"));
  EXPECT_FALSE(PathInside("/app/docs", "/app/docs"));
  EXPECT_FALSE(PathInside("/app/docs", "/app"));
  EXPECT_FALSE(PathInside("/app/docs", "/elsewhere/file"));
  EXPECT_FALSE(PathInside("/", "/"));
  EXPECT_FALSE(PathInside("", "/file"));
  EXPECT_FALSE(PathInside("docs", "docs/file"));
}
