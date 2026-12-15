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
 * JNI-backed VAD engine (shared C API AcceptWaveform / Flush / Front / Pop). Each call leases the
 * engine in the native registry for its duration (common/init/SoEngineRegistry.h) and throws a
 * coded VAD_INSTANCE_NOT_FOUND once the id has no usable engine; no Kotlin handle, no gate.
 */
interface VadRuntime {
  fun acceptWaveform(chunk: FloatArray)
  fun flush()
  fun reset()
  fun isSpeechDetected(): Boolean
  fun popSegments(): List<VadSegment>
}

/**
 * What a live pipeline needs of a VAD instance: [sampleRate] and [windowSize] are what the native
 * engine runs with (read from native code at the start; the defaults live only there).
 */
data class VadInstanceConfig(
  val instanceId: String,
  val sampleRate: Int,
  val windowSize: Int,
  val runtime: VadRuntime,
)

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

/** Consume private JNI fields before passing the remaining fields to React. */
internal fun vadInitPayload(raw: HashMap<String, Any>): Map<String, Any> {
  check(raw.remove("success") == true) { "Expected a successful VAD init" }
  return raw
}

internal class VadOfflineResult(raw: HashMap<String, Any>) {
  val sampleRate = (raw.remove("sampleRate") as Number).toInt()
  val segments = raw.remove("segments") as List<*>
  val stats: Map<String, Any> = raw
}
