package com.sherpaonnx.vad.core

/**
 * A VAD segment. Positions are 64-bit like sherpa-onnx's (a long live session passes
 * INT32_MAX samples); the segment buffer stores 32-bit ones, see [toSegmentSample].
 */
data class VadSegment(
  val startSample: Long,
  val endSample: Long,
  /** Segment length in µs (from samples, in the native VAD wrapper). */
  val durationUs: Long,
)

/**
 * JNI-backed VAD engine (shared C API AcceptWaveform / Flush / Front / Pop).
 * No Kotlin AAR handle.
 */
interface VadRuntime {
  fun acceptWaveform(chunk: FloatArray)
  fun flush()
  fun reset()
  fun isSpeechDetected(): Boolean
  fun popSegments(): List<VadSegment>
  fun close()
}

/**
 * A running VAD instance. [modelType], [sampleRate] and [windowSize] are what the native engine
 * resolved at init (the defaults live only in native code).
 */
data class VadInstanceConfig(
  val instanceId: String,
  val modelType: String,
  val sampleRate: Int,
  val windowSize: Int,
  val runtime: VadRuntime,
) {
  fun gateKey(): String = "vad:$instanceId"
}

data class VadSummary(
  val chunksProcessed: Long,
  val unitsRead: Long,
  val unitsWritten: Long,
  val segmentCount: Int,
  /** Total detected speech, in µs. */
  val speechDurationUs: Long,
)

/** A VAD position as the 32-bit sample index the segment buffer stores (saturates, never wraps). */
fun Long.toSegmentSample(): Int = coerceIn(0L, Int.MAX_VALUE.toLong()).toInt()
