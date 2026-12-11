package com.sherpaonnx.livePipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion

/** The `streamingPipelineCompleted` event every streaming pipeline ends with. */
internal object StreamingPipelineEvents {
  /**
   * The only place that builds its payload (`pipelineId`, `reason`, `chunksProcessed`,
   * `unitsRead`, `unitsWritten`, `error`, `errorCode`); does nothing without a running React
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
      }
      context
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("streamingPipelineCompleted", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }
}
