package com.sherpaonnx.audio.pipeline

import java.util.concurrent.CompletableFuture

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
)

data class StreamingPipelineCompletion(
  val pipelineId: String,
  val reason: String,
  val chunksProcessed: Long,
  val unitsRead: Long,
  val unitsWritten: Long,
  val error: String? = null,
  val errorCode: String? = null,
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
