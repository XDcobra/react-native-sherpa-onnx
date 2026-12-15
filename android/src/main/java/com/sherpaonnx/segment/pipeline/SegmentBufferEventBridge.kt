package com.sherpaonnx.segment.pipeline

/**
 * Injected by [com.sherpaonnx.SherpaOnnxModule] to emit [pipelineLiveSegmentAppended] to JS. The
 * payload is built by the shared C++ builder (common/events) and handed over as a plain map.
 */
object SegmentBufferEventBridge {
  @JvmField
  var emitSegmentAppended: ((payload: Map<String, Any?>) -> Unit)? = null

  /** Called from the shared SegEngine after a speech segment is committed. */
  @JvmStatic
  fun emitFromNative(payload: java.util.HashMap<String, Any?>) {
    emitSegmentAppended?.invoke(payload)
  }

  /** The event of a segment a Kotlin buffer handle committed (the payload comes from C++). */
  internal fun emit(bufferId: String, record: SegmentRecord, segmentIndex: Int, totalSegments: Int) {
    val emitter = emitSegmentAppended ?: return
    val payload =
      SegmentBufferNative.nativeBuildAppendedPayload(
        bufferId,
        record.id,
        record.kind,
        segmentIndex,
        totalSegments,
        record.sourceAudioBufferId,
        record.startSample,
        record.endSample,
        record.sampleRate,
        record.durationUs,
        record.confidence != null,
        record.confidence ?: 0.0,
      ) ?: return
    emitter(payload)
  }
}
