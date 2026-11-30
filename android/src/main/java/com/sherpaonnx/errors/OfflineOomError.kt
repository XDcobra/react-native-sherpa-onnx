package com.sherpaonnx.errors

/** Shared message for out-of-memory rejections; each module raises its own `<MODULE>_OUT_OF_MEMORY` code. */
object OfflineOomError {
  fun message(feature: String): String =
    "Not enough memory for offline $feature. Please use a streaming mode for large inputs. " +
      "Alternatively, use the segmentation engine to process smaller segments with offline models " +
      "(see docs/segmentation-engine.md)."

  /** Same message with the native exception text appended, for a native `std::bad_alloc`. */
  fun message(feature: String, nativeDetail: String?): String {
    val base = message(feature)
    val detail = nativeDetail?.takeIf { it.isNotBlank() } ?: return base
    return "$base ($detail)"
  }

  /** Message for an out-of-memory while loading a model (initialization), with the native text appended when present. */
  fun initMessage(feature: String, nativeDetail: String? = null): String {
    val base = "Not enough memory to load the $feature model. Close other apps or use a smaller model."
    val detail = nativeDetail?.takeIf { it.isNotBlank() } ?: return base
    return "$base ($detail)"
  }
}
