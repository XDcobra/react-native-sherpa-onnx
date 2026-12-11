package com.sherpaonnx.livePipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion

/** The `streamingPipelineCompleted` event every streaming pipeline ends with. */
internal object StreamingPipelineEvents {
  /** `{ bufferId, bufferRole, bufferKind }` of a failure that names a buffer (event and status). */
  fun errorBufferMap(buffer: PipelineErrorBuffer): WritableMap = Arguments.createMap().apply {
    putString("bufferId", buffer.bufferId)
    putString("bufferRole", buffer.bufferRole)
    putString("bufferKind", buffer.bufferKind)
  }

  /**
   * The only place that builds its payload (`pipelineId`, `reason`, `chunksProcessed`,
   * `unitsRead`, `unitsWritten`, `error`, `errorCode`, and `errorBuffer` when the failure names a
   * buffer); does nothing without a running React
   * instance.
   */
  fun emitCompleted(context: ReactApplicationContext, completion: StreamingPipelineCompletion) {
    if (!context.hasActiveReactInstance()) return
    try {
      val payload = Arguments.createMap().apply {
        putString("pipelineId", completion.pipelineId)
        putString("reason", completion.reason)
        putDouble("chunksProcessed", completion.chunksProcessed.toDouble())
        putDouble("unitsRead", completion.unitsRead.toDouble())
        putDouble("unitsWritten", completion.unitsWritten.toDouble())
        if (completion.error != null) putString("error", completion.error) else putNull("error")
        if (completion.errorCode != null) putString("errorCode", completion.errorCode) else putNull("errorCode")
        if (completion.reason == "error") completion.errorBuffer?.let { putMap("errorBuffer", errorBufferMap(it)) }
      }
      context
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("streamingPipelineCompleted", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }
}
