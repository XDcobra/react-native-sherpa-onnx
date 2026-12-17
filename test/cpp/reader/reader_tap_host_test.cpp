#include "ReaderTap.h"

#include <gtest/gtest.h>

using sherpa_onnx::reader::kReaderTapMaxSeconds;
using sherpa_onnx::reader::ReaderTapAction;
using sherpa_onnx::reader::TapAction;

TEST(ReaderTap, DispatchesShortTapWithoutSelection) {
  EXPECT_EQ(ReaderTapAction(0.10, false, false, false), TapAction::Dispatch);
}

TEST(ReaderTap, OnlyOutsideTapDismissesExistingSelection) {
  EXPECT_EQ(ReaderTapAction(0.10, true, false, false), TapAction::ClearSelection);
  EXPECT_EQ(ReaderTapAction(0.10, true, true, false), TapAction::Ignore);
}

TEST(ReaderTap, LeavesNewOrChangedSelectionToUIKit) {
  EXPECT_EQ(ReaderTapAction(0.10, false, false, true), TapAction::Ignore);
  EXPECT_EQ(ReaderTapAction(0.10, true, false, true), TapAction::Ignore);
}

TEST(ReaderTap, IgnoresHoldsEvenWithAnExistingSelection) {
  EXPECT_EQ(ReaderTapAction(0.60, false, false, false), TapAction::Ignore);
  EXPECT_EQ(ReaderTapAction(0.60, false, false, true), TapAction::Ignore);
  EXPECT_EQ(ReaderTapAction(1.20, true, false, false), TapAction::Ignore);
}

TEST(ReaderTap, RequiresACompletedTouchBelowTheTapLimit) {
  EXPECT_EQ(ReaderTapAction(-1, false, false, false), TapAction::Ignore);
  EXPECT_EQ(ReaderTapAction(kReaderTapMaxSeconds - 0.001, false, false, false), TapAction::Dispatch);
  EXPECT_EQ(ReaderTapAction(kReaderTapMaxSeconds, false, false, false), TapAction::Ignore);
}
