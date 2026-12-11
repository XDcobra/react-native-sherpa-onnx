package com.sherpaonnx.text.pipeline

/**
 * Shared live-text types (segment + spooling mode).
 */

data class TextSegment(
  val text: String,
  val tokens: Array<String>,
  /** Token start times in µs. */
  val timestampsUs: LongArray,
  /** Segment start on the stream timeline in µs; null when unknown. Token times are relative to it. */
  val startTimeUs: Long? = null,
  val source: String,
  val segmentIndex: Int,
  val meta: Map<String, Any?>? = null,
)

enum class TextSpoolingMode {
  OFF,
  AUTO,
  ON;

  fun rawValue(): String =
    when (this) {
      OFF -> "off"
      AUTO -> "auto"
      ON -> "on"
    }

  companion object {
    /**
     * The mode a native create took (`nativeLiveSpoolingMode`: 0 off, 1 auto, 2 on). The native
     * create is the one parser of the mode string; Kotlin never parses it again.
     */
    fun fromNative(value: Int): TextSpoolingMode =
      when (value) {
        0 -> OFF
        1 -> AUTO
        else -> ON
      }
  }
}
