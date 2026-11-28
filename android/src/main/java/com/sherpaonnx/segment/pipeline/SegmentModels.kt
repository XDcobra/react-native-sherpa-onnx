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
    fun fromRaw(raw: String?): SegmentSpoolingMode {
      return when (raw?.trim()?.lowercase()) {
        "off" -> OFF
        "auto" -> AUTO
        "on", null, "" -> ON
        else -> throw SegmentPipelineException(
          SegmentErrorCodes.INVALID_ARGUMENT,
          "Invalid segment spooling mode: $raw. Use 'off', 'auto', or 'on'."
        )
      }
    }
  }
}
