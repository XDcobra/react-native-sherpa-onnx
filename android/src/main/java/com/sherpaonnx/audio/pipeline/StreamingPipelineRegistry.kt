package com.sherpaonnx.audio.pipeline

import android.os.Handler
import android.os.Looper
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap

private const val PIPELINE_COMPLETION_POLL_MS = 20L

/**
 * Tracks live [StreamingPipelineWorker] instances and notifies completion.
 *
 * Completion callbacks (and registry [remove]) are posted onto the main/UI looper.
 * Callers typically build RN `WritableMap` / HybridData and emit JS events; doing that on
 * ForkJoinPool races DestructorThread and aborts with
 * `JNI DETECTED ERROR … jobject is an invalid local reference` in `DeleteGlobalRef`.
 */
/** The id is neither live nor finished: it never existed (module code `PIPELINE_NOT_FOUND`). */
class PipelineNotFoundException(pipelineId: String) :
  IllegalArgumentException("Streaming pipeline '$pipelineId' not found")

object StreamingPipelineRegistry {
  private val pipelines = ConcurrentHashMap<String, StreamingPipelineWorker>()
  private val completionCallbacks =
    ConcurrentHashMap<String, (StreamingPipelineCompletion) -> Unit>()
  /**
   * Stop requests with the worker error that existed when the stop was requested.
   * An error recorded before the stop wins over "stopped" in the completion.
   */
  private data class StopRequest(val errorBeforeStop: String?, val errorCodeBeforeStop: String?)

  /**
   * Final status of pipelines that left the registry (completed, stopped or removed), newest
   * last, bounded. A control call that arrives after the pipeline finished (a stop that raced
   * the completion) resolves as a no-op instead of "not found"; unknown ids stay unknown.
   */
  private const val MAX_FINISHED_PIPELINES = 256
  private val finishedPipelines = object : LinkedHashMap<String, StreamingPipelineStatus>() {
    override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, StreamingPipelineStatus>?): Boolean =
      size > MAX_FINISHED_PIPELINES
  }

  private val stopRequested = ConcurrentHashMap<String, StopRequest>()
  // Lazy: JVM unit tests replace [completionPoster] and must not touch Looper at class init.
  private val mainHandler by lazy { Handler(Looper.getMainLooper()) }

  private val defaultCompletionPoster: (() -> Unit) -> Unit = { block ->
    if (Looper.myLooper() == Looper.getMainLooper()) {
      block()
    } else {
      mainHandler.post(block)
    }
  }

  /**
   * Where completion callbacks + release run. Production uses the main looper.
   * Unit tests may replace this (no Robolectric) to assert marshaling without JNI.
   */
  @Volatile
  internal var completionPoster: (() -> Unit) -> Unit = defaultCompletionPoster

  internal fun resetCompletionPosterForTests() {
    completionPoster = defaultCompletionPoster
  }

  fun registerAndStart(
    worker: StreamingPipelineWorker,
    onCompleted: ((StreamingPipelineCompletion) -> Unit)? = null,
  ): String {
    pipelines[worker.pipelineId] = worker
    if (onCompleted != null) {
      completionCallbacks[worker.pipelineId] = onCompleted
    }
    try {
      worker.start()
    } catch (e: Throwable) {
      // A worker that cannot start (its input buffer was moved or released) leaves no entry.
      pipelines.remove(worker.pipelineId)
      completionCallbacks.remove(worker.pipelineId)
      throw e
    }
    watchCompletion(worker)
    return worker.pipelineId
  }

  private fun watchCompletion(worker: StreamingPipelineWorker) {
    CompletableFuture.runAsync {
      while (worker.isRunning) {
        try {
          Thread.sleep(PIPELINE_COMPLETION_POLL_MS)
        } catch (_: InterruptedException) {
          break
        }
      }

      val status = try {
        worker.getStatus()
      } catch (e: Exception) {
        StreamingPipelineStatus(
          isRunning = false,
          chunksProcessed = 0,
          unitsRead = 0,
          unitsWritten = 0,
          error = e.message ?: "Failed to resolve pipeline status",
        )
      }

      val stopRequest = stopRequested.remove(worker.pipelineId)
      val errorBeforeStop = stopRequest?.errorBeforeStop?.takeIf { it.isNotBlank() }
      val codeBeforeStop = stopRequest?.errorCodeBeforeStop
      val failedBeforeStop = errorBeforeStop != null
      val reason = when {
        failedBeforeStop -> "error"
        stopRequest != null -> "stopped"
        !status.error.isNullOrBlank() -> "error"
        else -> "completed"
      }

      val completion = StreamingPipelineCompletion(
        pipelineId = worker.pipelineId,
        reason = reason,
        chunksProcessed = status.chunksProcessed,
        unitsRead = status.unitsRead,
        unitsWritten = status.unitsWritten,
        error = if (failedBeforeStop) errorBeforeStop else status.error,
        errorCode = if (failedBeforeStop) codeBeforeStop else status.errorCode,
      )

      val callback = completionCallbacks.remove(worker.pipelineId)
      completionPoster {
        try {
          callback?.invoke(completion)
        } finally {
          remove(worker.pipelineId)
        }
      }
    }
  }

  fun get(pipelineId: String): StreamingPipelineWorker? = pipelines[pipelineId]

  /** Final status of a pipeline that already finished, or null when it is unknown or still live. */
  fun getFinishedStatus(pipelineId: String): StreamingPipelineStatus? =
    synchronized(finishedPipelines) { finishedPipelines[pipelineId] }

  fun stop(pipelineId: String) {
    val worker = pipelines[pipelineId] ?: return // finished or unknown: stop is a no-op
    // Snapshot the error before stop() so a failure caused by the stop itself is not counted.
    val before = try {
      worker.getStatus()
    } catch (_: Exception) {
      null
    }
    stopRequested.putIfAbsent(pipelineId, StopRequest(before?.error, before?.errorCode))
    worker.stop()
  }

  fun flush(pipelineId: String): CompletableFuture<Unit> {
    val worker = pipelines[pipelineId]
      ?: return notFoundOrFinished(pipelineId)
    return worker.flush()
  }

  fun reset(pipelineId: String): CompletableFuture<Unit> {
    val worker = pipelines[pipelineId]
      ?: return notFoundOrFinished(pipelineId)
    return worker.reset()
  }

  private fun notFoundOrFinished(pipelineId: String): CompletableFuture<Unit> =
    if (getFinishedStatus(pipelineId) != null) {
      CompletableFuture.completedFuture(Unit)
    } else {
      CompletableFuture<Unit>().also {
        it.completeExceptionally(PipelineNotFoundException(pipelineId))
      }
    }

  fun getStatus(pipelineId: String): StreamingPipelineStatus? {
    return pipelines[pipelineId]?.getStatus() ?: getFinishedStatus(pipelineId)
  }

  fun remove(pipelineId: String) {
    val worker = pipelines.remove(pipelineId) ?: return
    val finalStatus = try {
      worker.getStatus().copy(isRunning = false)
    } catch (_: Exception) {
      StreamingPipelineStatus(
        isRunning = false, chunksProcessed = 0, unitsRead = 0, unitsWritten = 0, error = null,
      )
    }
    synchronized(finishedPipelines) { finishedPipelines[pipelineId] = finalStatus }
    worker.release()
  }

  fun clear() {
    pipelines.values.forEach { it.release() }
    pipelines.clear()
    completionCallbacks.clear()
    stopRequested.clear()
    synchronized(finishedPipelines) { finishedPipelines.clear() }
  }
}
