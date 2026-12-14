package com.sherpaonnx.livePipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.errors.ProviderErrors

/** The `streamingPipelineCompleted` event every streaming pipeline ends with. */
internal object StreamingPipelineEvents {
  /** `{ bufferId, bufferRole, bufferKind }` of a failure that names a buffer (event and status). */
  fun errorBufferMap(buffer: PipelineErrorBuffer): WritableMap = Arguments.createMap().apply {
    putString("bufferId", buffer.bufferId)
    putString("bufferRole", buffer.bufferRole)
    putString("bufferKind", buffer.bufferKind)
  }

  /**
   * The execution provider of a `<MODULE>_PROVIDER_FAILED` failure (`errorProvider` of the event and
   * the status), null for any other failure. Decided by the code, never by reading the message.
   */
  fun errorProviderOf(errorCode: String?, error: String?): String? =
    if (ProviderErrors.isProviderFailedCode(errorCode)) ProviderErrors.providerOfMessage(error) else null

  /**
   * The fields every pipeline status carries (`getStreamingPipelineStatus`, `getVadPipelineStatus`):
   * `pipelineId`, `isRunning`, the counters, `error` and `errorCode`, and for a failure
   * `errorProvider` and `errorBuffer`. A blank error is no error.
   */
  fun putStatusFields(target: WritableMap, pipelineId: String, status: StreamingPipelineStatus) {
    target.putString("pipelineId", pipelineId)
    target.putBoolean("isRunning", status.isRunning)
    target.putDouble("chunksProcessed", status.chunksProcessed.toDouble())
    target.putDouble("unitsRead", status.unitsRead.toDouble())
    target.putDouble("unitsWritten", status.unitsWritten.toDouble())
    val hasError = !status.error.isNullOrBlank()
    if (hasError) target.putString("error", status.error) else target.putNull("error")
    if (status.errorCode.isNullOrBlank()) target.putNull("errorCode") else target.putString("errorCode", status.errorCode)
    if (hasError) {
      errorProviderOf(status.errorCode, status.error)?.let { target.putString("errorProvider", it) }
      status.errorBuffer?.let { target.putMap("errorBuffer", errorBufferMap(it)) }
    }
  }

  /**
   * `userInfo` of a rejection for a failed pipeline (a control call on a finished pipeline): the
   * provider (`{ provider, phase: 'run' }`) for a `<MODULE>_PROVIDER_FAILED` failure, else the
   * buffer it names, else null. The same shape as the rejection of `completed` in JS.
   */
  fun failureUserInfo(errorCode: String?, error: String?, buffer: PipelineErrorBuffer?): WritableMap? {
    errorProviderOf(errorCode, error)?.let { return ProviderErrors.userInfo(it) }
    return buffer?.let { errorBufferMap(it) }
  }

  /**
   * The only place that builds its payload (`pipelineId`, `reason`, `chunksProcessed`,
   * `unitsRead`, `unitsWritten`, `error`, `errorCode`, `errorProvider` when the failure is a provider failure, and `errorBuffer` when the failure names a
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
        if (completion.reason == "error") errorProviderOf(completion.errorCode, completion.error)?.let { putString("errorProvider", it) }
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
