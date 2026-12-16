package com.sherpaonnx.segment.pipeline

import com.sherpaonnx.audio.TimeConv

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
    /** Frames at [sampleRate] -> whole µs (floor), as the native segment registry. */
    fun framesToUs(frames: Long, sampleRate: Int): Long = TimeConv.framesToUs(frames, sampleRate)
  }
}
