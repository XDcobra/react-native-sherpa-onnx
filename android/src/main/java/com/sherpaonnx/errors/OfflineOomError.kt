package com.sherpaonnx.errors

/** Shared message for out-of-memory rejections; each module raises its own `<MODULE>_OUT_OF_MEMORY` code. */
object OfflineOomError {
  fun message(feature: String): String =
    "Not enough memory for offline $feature. Please use a streaming mode for large inputs. " +
      "Alternatively, use the segmentation engine to process smaller segments with offline models " +
      "(see docs/segmentation-engine.md)."
}
