package com.sherpaonnx.audio.pipeline

import java.util.concurrent.CompletableFuture

/**
 * The buffer a pipeline failure names (a live output that went away); the completion hands it to
 * JS as the rejection's `userInfo` (`bufferId`, `bufferRole`, `bufferKind`).
 */
data class PipelineErrorBuffer(
  val bufferId: String,
  val bufferRole: String,
  val bufferKind: String,
)

data class StreamingPipelineStatus(
  val isRunning: Boolean,
  val chunksProcessed: Long,
  val unitsRead: Long,
  val unitsWritten: Long,
  val error: String? = null,
  /** Module error code of [error] (for example `STT_OUT_OF_MEMORY`), when the failure has one. */
  val errorCode: String? = null,
  /**
   * The pipeline ended because its output buffer was finalized while it ran: a normal end
   * (completion reason `outputFinalized`), not a failure.
   */
  val outputFinalized: Boolean = false,
  /** The buffer [error] names (an output that went away), null when none. */
  val errorBuffer: PipelineErrorBuffer? = null,
)

data class StreamingPipelineCompletion(
  val pipelineId: String,
  val reason: String,
  val chunksProcessed: Long,
  val unitsRead: Long,
  val unitsWritten: Long,
  val error: String? = null,
  val errorCode: String? = null,
  /** The buffer the failure names (reason `error` only), null when none. */
  val errorBuffer: PipelineErrorBuffer? = null,
)

interface StreamingPipelineWorker {
  val pipelineId: String
  val isRunning: Boolean

  fun start()

  fun stop()

  fun flush(): CompletableFuture<Unit>

  fun reset(): CompletableFuture<Unit>

  fun getStatus(): StreamingPipelineStatus

  fun release()
}
