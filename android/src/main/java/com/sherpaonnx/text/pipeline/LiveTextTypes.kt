package com.sherpaonnx.text.pipeline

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
