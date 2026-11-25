// Android onTrimMemory level -> pressure level (API 34 stopped sending the
// levels above BACKGROUND, so BACKGROUND must reach critical there).
#include "MemoryPressureMap.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {
constexpr int kUiHidden = 20;
constexpr int kBackground = 40;
constexpr int kModerate = 60;
constexpr int kComplete = 80;
}  // namespace

TEST(MemoryPressureMap, BeforeApi34OnlyCompleteIsCritical) {
  for (int sdk : {24, 29, 33}) {
    EXPECT_EQ(MapAndroidTrimLevel(kUiHidden, sdk), MemoryPressureLevel::Moderate);
    EXPECT_EQ(MapAndroidTrimLevel(kBackground, sdk), MemoryPressureLevel::Moderate);
    EXPECT_EQ(MapAndroidTrimLevel(kModerate, sdk), MemoryPressureLevel::Moderate);
    EXPECT_EQ(MapAndroidTrimLevel(kComplete, sdk), MemoryPressureLevel::Critical);
  }
}

TEST(MemoryPressureMap, Api34BackgroundIsCritical) {
  for (int sdk : {34, 35, 36}) {
    EXPECT_EQ(MapAndroidTrimLevel(kUiHidden, sdk), MemoryPressureLevel::Moderate);
    EXPECT_EQ(MapAndroidTrimLevel(kBackground, sdk), MemoryPressureLevel::Critical);
    EXPECT_EQ(MapAndroidTrimLevel(kComplete, sdk), MemoryPressureLevel::Critical);
  }
}
