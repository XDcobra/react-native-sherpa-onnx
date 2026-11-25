#pragma once

#include "VideoTypes.h"

namespace sherpa_onnx::video {

// Maps an Android ComponentCallbacks2.onTrimMemory level to a pressure level.
// Before API 34 the system reports the critical levels (RUNNING_CRITICAL 15,
// COMPLETE 80) and `onLowMemory`, so only level >= 80 is critical. Since API 34
// the system sends only UI_HIDDEN (20) and BACKGROUND (40) and no longer calls
// `onLowMemory`; the app being in the background (40) is the strongest signal
// that can still arrive, so it counts as critical there.
inline MemoryPressureLevel MapAndroidTrimLevel(int level, int sdkInt) {
  const int criticalFrom = sdkInt >= 34 ? 40 : 80;
  return level >= criticalFrom ? MemoryPressureLevel::Critical
                               : MemoryPressureLevel::Moderate;
}

}  // namespace sherpa_onnx::video
