package com.sherpaonnx.diarization.core

/** Take the private timeline before resolving the empty public timeline and its count. */
internal class DiarizationWrittenResult(raw: HashMap<String, Any>) {
  val sampleRate = (raw["sampleRate"] as? Number)?.toInt()?.takeIf { it > 0 }
    ?: error("Diarization result carries no sample rate")

  @Suppress("UNCHECKED_CAST")
  val segments = raw.remove("segmentsToWrite") as List<Map<String, Any>>
  val payload: Map<String, Any> = raw

  init {
    check((raw["segmentCount"] as? Number)?.toLong() == segments.size.toLong()) {
      "Diarization segment count mismatch"
    }
  }
}
