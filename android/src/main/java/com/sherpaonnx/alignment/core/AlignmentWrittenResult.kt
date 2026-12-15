package com.sherpaonnx.alignment.core

/** Only the receipt crosses the JS bridge. The segment buffer owns the timed rows. */
internal class AlignmentWrittenResult(raw: HashMap<String, Any>) {
  @Suppress("UNCHECKED_CAST")
  val segments = raw.remove("segmentsToWrite") as List<Map<String, Any>>
  val payload: Map<String, Any> = raw

  init {
    check((raw["segmentsWritten"] as? Number)?.toLong() == segments.size.toLong()) {
      "Alignment segment count mismatch"
    }
  }
}
