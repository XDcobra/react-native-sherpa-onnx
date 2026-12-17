#pragma once

namespace sherpa_onnx::reader {

enum class TapAction { Ignore, ClearSelection, Dispatch };

inline constexpr double kReaderTapMaxSeconds = 0.35;

// UIKit handles selection gestures. The reader only acts on short taps.
constexpr TapAction ReaderTapAction(double seconds, bool hadSelection, bool beganInsideSelection,
                                    bool hasNewSelection) {
  if (!(seconds >= 0 && seconds < kReaderTapMaxSeconds) || beganInsideSelection || hasNewSelection) {
    return TapAction::Ignore;
  }
  return hadSelection ? TapAction::ClearSelection : TapAction::Dispatch;
}

}  // namespace sherpa_onnx::reader
