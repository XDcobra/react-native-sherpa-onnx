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

enum class SegmentSpoolingMode {
  OFF,
  AUTO,
  ON;

  fun rawValue(): String = when (this) {
    OFF -> "off"
    AUTO -> "auto"
    ON -> "on"
  }

  companion object {
    /**
     * The mode a native create took (`nativeLiveSpoolingMode`: 0 off, 1 auto, 2 on). The native
     * create is the one parser of the mode string; Kotlin never parses it again.
     */
    fun fromNative(value: Int): SegmentSpoolingMode =
      when (value) {
        0 -> OFF
        1 -> AUTO
        else -> ON
      }
  }
}
