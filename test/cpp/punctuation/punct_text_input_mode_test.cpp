#include "punct-text-input-mode.h"

#include <gtest/gtest.h>

using sherpaonnx::punct_text::kDefaultInputModeOffline;
using sherpaonnx::punct_text::kDefaultInputModeOnline;
using sherpaonnx::punct_text::ResolvePunctuationTextInputMode;

TEST(PunctTextInputMode, DefaultsPerEngineFamily) {
  EXPECT_STREQ(kDefaultInputModeOffline, "none");
  EXPECT_STREQ(kDefaultInputModeOnline, "lower");
}

TEST(PunctTextInputMode, KnownModesPassThrough) {
  EXPECT_EQ(ResolvePunctuationTextInputMode("none", kDefaultInputModeOnline), "none");
  EXPECT_EQ(ResolvePunctuationTextInputMode("lower", kDefaultInputModeOffline), "lower");
}

TEST(PunctTextInputMode, UnknownEmptyOrMissingFallsBackToTheDefault) {
  EXPECT_EQ(ResolvePunctuationTextInputMode(nullptr, kDefaultInputModeOffline), "none");
  EXPECT_EQ(ResolvePunctuationTextInputMode("", kDefaultInputModeOnline), "lower");
  EXPECT_EQ(ResolvePunctuationTextInputMode("upper", kDefaultInputModeOnline), "lower");
  EXPECT_EQ(ResolvePunctuationTextInputMode("Lower", kDefaultInputModeOffline), "none");
}
