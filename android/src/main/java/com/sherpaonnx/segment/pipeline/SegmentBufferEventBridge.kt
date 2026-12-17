package com.sherpaonnx.segment.pipeline

/**
 * Injected by [com.sherpaonnx.SherpaOnnxModule] to emit [pipelineLiveSegmentAppended] to JS. The
 * payload is built by the shared C++ builder (common/events) and handed over as a plain map.
 */
object SegmentBufferEventBridge {
  @Volatile
  @JvmField
  var emitSegmentAppended: ((payload: Map<String, Any?>) -> Unit)? = null

  /** Called in commit order by the shared segment registry. */
  @JvmStatic
  fun emitFromNative(payload: java.util.HashMap<String, Any?>) {
    emitSegmentAppended?.invoke(payload)
  }
}
