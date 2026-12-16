package com.sherpaonnx.segment.pipeline

data class SegmentRecord(
  val id: String,
  val kind: String,
  val sourceAudioBufferId: String,
  val startSample: Int,
  val endSample: Int,
  val sampleRate: Int,
  /** Segment length in µs (Long: an hour is 3.6e9 µs). */
  val durationUs: Long,
  val confidence: Double? = null,
  val payloadJson: String? = null,
) {
  companion object {
    /** Frames at [sampleRate] -> whole µs (rounded), as the native segment registry. */
    fun framesToUs(frames: Long, sampleRate: Int): Long {
      if (sampleRate <= 0 || frames <= 0L) return 0L
      return (frames * 1_000_000L + sampleRate / 2) / sampleRate
    }
  }
}
