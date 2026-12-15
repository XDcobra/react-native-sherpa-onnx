package com.sherpaonnx.audio.pipeline

import android.os.Handler
import android.os.Looper
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.locks.LockSupport

/** First poll interval of a completion watcher; it doubles up to [PIPELINE_COMPLETION_POLL_MAX_MS]. */
private const val PIPELINE_COMPLETION_POLL_MS = 20L

/**
 * Longest wait between two polls: a pipeline that runs for hours (a recording) is not polled 50
 * times a second. A stop wakes its watcher at once, so the cap only delays a worker that ended by
 * itself.
 */
private const val PIPELINE_COMPLETION_POLL_MAX_MS = 250L

/** The id is neither live nor finished: it never existed (module code `PIPELINE_NOT_FOUND`). */
class PipelineNotFoundException(pipelineId: String) :
  IllegalArgumentException("Streaming pipeline '$pipelineId' not found")

/**
 * A control call (flush, reset) reached a pipeline that already finished. [errorCode] and
 * [failure] are set when it ended with an error; otherwise the module code is `PIPELINE_NOT_RUNNING`.
 */
class PipelineNotRunningException(
  pipelineId: String,
  val failure: String?,
  val errorCode: String?,
  /** The buffer the stored failure names (an output that went away), null when none. */
  val errorBuffer: PipelineErrorBuffer? = null,
) : IllegalStateException(failure ?: "Streaming pipeline '$pipelineId' already finished") {
  /** The code a rejected control promise carries. */
  val code: String
    get() = if (failure.isNullOrBlank()) "PIPELINE_NOT_RUNNING" else streamingPipelineFailureCode(errorCode, failure)
  /** `userInfo` of the rejection: the provider of a provider failure, else the named buffer. */
  val userInfo: com.facebook.react.bridge.WritableMap?
    get() = if (failure.isNullOrBlank()) null
    else com.sherpaonnx.livePipeline.StreamingPipelineEvents.failureUserInfo(errorCode, failure, errorBuffer)
}

/**
 * Module code of a stored failure: its [errorCode] (every worker stores the module code there,
 * a provider failure `<MODULE>_PROVIDER_FAILED`, out of memory `<MODULE>_OUT_OF_MEMORY`), else
 * `PIPELINE_FAILED`. A blank [errorCode] counts as unset; the message is never read for a code.
 */
@Suppress("UNUSED_PARAMETER")
internal fun streamingPipelineFailureCode(errorCode: String?, failure: String?): String =
  errorCode?.takeIf { it.isNotBlank() } ?: "PIPELINE_FAILED"

/**
 * Tracks live [StreamingPipelineWorker] instances and notifies completion.
 *
 * Completion callbacks (and registry [remove]) are posted onto the main/UI looper.
 * Callers typically build RN `WritableMap` / HybridData and emit JS events; doing that on
 * ForkJoinPool races DestructorThread and aborts with
 * `JNI DETECTED ERROR … jobject is an invalid local reference` in `DeleteGlobalRef`.
 */
object StreamingPipelineRegistry {
  // A replacement module can exist before its predecessor shuts down.
  internal fun invalidate(moduleInvalidated: AtomicBoolean) {
    if (moduleInvalidated.compareAndSet(false, true)) {
      watchers.values.forEach {
        if (it.moduleInvalidated === moduleInvalidated) LockSupport.unpark(it.thread)
      }
    }
  }

  private val pipelines = ConcurrentHashMap<String, StreamingPipelineWorker>()
  private val completionCallbacks =
    ConcurrentHashMap<String, (StreamingPipelineCompletion) -> Unit>()

  /** The watcher thread of each running pipeline, woken by [stop] so a stop is seen at once. */
  private class Watcher(val thread: Thread, val moduleInvalidated: AtomicBoolean)
  private val watchers = ConcurrentHashMap<String, Watcher>()
  /**
   * Stop requests with the worker error that existed when the stop was requested.
   * An error recorded before the stop wins over "stopped" in the completion.
   */
  private data class StopRequest(
    val errorBeforeStop: String?,
    val errorCodeBeforeStop: String?,
    val errorBufferBeforeStop: PipelineErrorBuffer? = null,
  )

  /**
   * Final status of pipelines that left the registry (completed, stopped or removed), newest
   * last, bounded. A stop or status call that arrives after the pipeline finished (a stop that
   * raced the completion) resolves instead of "not found"; flush resolves too unless the pipeline failed; reset rejects like the JS
   * handle ([PipelineNotRunningException]); unknown ids stay unknown.
   */
  private const val MAX_FINISHED_PIPELINES = 256
  private val finishedPipelines = object : LinkedHashMap<String, StreamingPipelineStatus>() {
    override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, StreamingPipelineStatus>?): Boolean =
      size > MAX_FINISHED_PIPELINES
  }

  private val stopRequested = ConcurrentHashMap<String, StopRequest>()
  /**
   * Workers whose completion cleanup (the stop request removal) is done. Weak: a worker that is
   * gone leaves no entry behind.
   */
  private val completionHandled: MutableSet<StreamingPipelineWorker> =
    java.util.Collections.synchronizedSet(
      java.util.Collections.newSetFromMap(java.util.WeakHashMap<StreamingPipelineWorker, Boolean>()),
    )

  internal fun isCompletionHandled(worker: StreamingPipelineWorker): Boolean =
    completionHandled.contains(worker)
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

  /**
   * One daemon thread per running pipeline for its completion watcher (it polls until the worker
   * ended). The common ForkJoinPool is not used: it has few threads (cores - 1), so as many
   * concurrently running pipelines would keep every thread asleep in a watcher and a further
   * pipeline's watcher would wait in the queue, so its completion event would not come until
   * another pipeline ended and a `stop()` of it would wait for nothing.
   */
  private val watcherExecutor: Executor = Executors.newCachedThreadPool { runnable ->
    Thread(runnable, "pipeline-completion-watcher").apply { isDaemon = true }
  }

  fun registerAndStart(
    worker: StreamingPipelineWorker,
    onStarted: (() -> Unit)? = null,
    onCompleted: ((StreamingPipelineCompletion) -> Unit)? = null,
  ): String = registerAndStart(worker, AtomicBoolean(false), onStarted, onCompleted)

  internal fun registerAndStart(
    worker: StreamingPipelineWorker,
    moduleInvalidated: AtomicBoolean,
    onStarted: (() -> Unit)?,
    onCompleted: ((StreamingPipelineCompletion) -> Unit)?,
  ): String {
    pipelines[worker.pipelineId] = worker
    if (onCompleted != null) {
      completionCallbacks[worker.pipelineId] = onCompleted
    }
    try {
      worker.start()
    } catch (e: Throwable) {
      // A worker that cannot start leaves no entry.
      pipelines.remove(worker.pipelineId)
      completionCallbacks.remove(worker.pipelineId)
      throw e
    }
    try {
      // The worker owns its cursors from here: hand them over before anything else can throw.
      onStarted?.invoke()
      watchCompletion(worker, moduleInvalidated)
    } catch (e: Throwable) {
      // The worker runs but nothing would watch it: stop it and let its own cleanup free what it
      // owns (cursors, streams). The caller must not free them as well; [onStarted] told it the
      // worker started.
      pipelines.remove(worker.pipelineId, worker)
      completionCallbacks.remove(worker.pipelineId)
      try {
        worker.stop()
        worker.release()
      } catch (_: Throwable) {
      }
      throw e
    }
    return worker.pipelineId
  }

  private fun watchCompletion(worker: StreamingPipelineWorker, moduleInvalidated: AtomicBoolean) {
    CompletableFuture.runAsync({
      val watcher = Watcher(Thread.currentThread(), moduleInvalidated)
      watchers[worker.pipelineId] = watcher
      var waitMs = PIPELINE_COMPLETION_POLL_MS
      try {
        var stopping = false
        while (worker.isRunning) {
          if (!stopping && moduleInvalidated.get()) {
            // stop() can join. Only the watcher waits, never the invalidating module.
            try {
              // A timed-out control stop may already have removed this entry.
              // Use the captured worker even if its id is gone or was reassigned.
              if (pipelines[worker.pipelineId] === worker) stopRegistered(worker) else worker.stop()
              stopping = true
            } catch (_: Exception) {
              // Keep watching and retry if the worker is still running.
            }
          }
          // Parked, never spinning; [stop] unparks it. A spurious wake-up only polls once more.
          LockSupport.parkNanos(TimeUnit.MILLISECONDS.toNanos(waitMs))
          if (Thread.interrupted()) break
          waitMs = (waitMs * 2).coerceAtMost(PIPELINE_COMPLETION_POLL_MAX_MS)
        }
      } finally {
        watchers.remove(worker.pipelineId, watcher)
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

      // Kept until the removal below, so a flush or reset in between still sees the stop.
      val stopRequest = stopRequested[worker.pipelineId]
      val errorBeforeStop = stopRequest?.errorBeforeStop?.takeIf { it.isNotBlank() }
      val codeBeforeStop = stopRequest?.errorCodeBeforeStop
      val failedBeforeStop = errorBeforeStop != null
      val reason = when {
        failedBeforeStop -> "error"
        stopRequest != null -> "stopped"
        !status.error.isNullOrBlank() -> "error"
        status.outputFinalized -> "outputFinalized"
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
        errorBuffer = when {
          failedBeforeStop -> stopRequest?.errorBufferBeforeStop
          reason == "error" -> status.errorBuffer
          else -> null
        },
      )

      val callback = completionCallbacks.remove(worker.pipelineId)
      // Same view the completion event reports: only a run that ended in error keeps its error.
      val finalStatus = status.copy(
        isRunning = false,
        error = completion.error.takeIf { reason == "error" },
        errorCode = completion.errorCode.takeIf { reason == "error" },
        errorBuffer = completion.errorBuffer,
      )
      completionPoster {
        try {
          callback?.invoke(completion)
        } finally {
          remove(worker.pipelineId, finalStatus)
          // Flag first, then remove: a stop that inserts after the removal sees the flag and
          // removes its own request, one that inserted before is removed here.
          completionHandled.add(worker)
          stopRequested.remove(worker.pipelineId)
        }
      }
    }, watcherExecutor)
  }

  fun get(pipelineId: String): StreamingPipelineWorker? = pipelines[pipelineId]

  /** Final status of a pipeline that already finished, or null when it is unknown or still live. */
  fun getFinishedStatus(pipelineId: String): StreamingPipelineStatus? =
    synchronized(finishedPipelines) { finishedPipelines[pipelineId] }

  fun stop(pipelineId: String) {
    val worker = pipelines[pipelineId] ?: return // finished or unknown: stop is a no-op
    stopRegistered(worker)
  }

  private fun stopRegistered(worker: StreamingPipelineWorker) {
    val pipelineId = worker.pipelineId
    // Snapshot the error before stop() so a failure caused by the stop itself is not counted.
    val before = try {
      worker.getStatus()
    } catch (_: Exception) {
      null
    }
    // A worker that already ended (waiting for its removal) never reads the request again.
    if (before?.isRunning != false) {
      stopRequested.putIfAbsent(pipelineId, StopRequest(before?.error, before?.errorCode, before?.errorBuffer))
      // The completion cleanup may have finished between the snapshot and the insert; nothing
      // would remove the request again then. Only that case drops it: a worker that left the
      // registry (release, clear) but still runs still reads the request when it ends.
      if (isCompletionHandled(worker)) stopRequested.remove(pipelineId)
    }
    try {
      worker.stop()
    } finally {
      watchers[pipelineId]?.let { LockSupport.unpark(it.thread) }
    }
  }

  /**
   * A worker whose engine was destroyed or re-initialized under it ends by itself: this records
   * the end as a stop (completion reason `stopped`, no error), without joining the worker (it is
   * called from the worker's own thread). A no-op for a pipeline that is not registered.
   */
  fun noteStopped(pipelineId: String) {
    val worker = pipelines[pipelineId] ?: return
    stopRequested.putIfAbsent(pipelineId, StopRequest(null, null, null))
    if (isCompletionHandled(worker)) stopRequested.remove(pipelineId)
  }

  fun flush(pipelineId: String): CompletableFuture<Unit> {
    val worker = pipelines[pipelineId]
      ?: return notFoundOrFinished(pipelineId, forFlush = true)
    // Ended but not yet removed: the same answer as after the removal, whatever the event timing.
    if (!worker.isRunning) return finishedFlush(pipelineId, finalStatusOf(pipelineId, worker))
    return worker.flush()
  }

  fun reset(pipelineId: String): CompletableFuture<Unit> {
    val worker = pipelines[pipelineId]
      ?: return notFoundOrFinished(pipelineId)
    if (!worker.isRunning) return rejectFinished(pipelineId, finalStatusOf(pipelineId, worker))
    return worker.reset()
  }

  /** Flush on a finished pipeline: nothing left to flush when it ended well, the failure when it did not. */
  private fun finishedFlush(pipelineId: String, finished: StreamingPipelineStatus): CompletableFuture<Unit> =
    if (finished.error.isNullOrBlank()) CompletableFuture.completedFuture(Unit) else rejectFinished(pipelineId, finished)

  private fun notFoundOrFinished(pipelineId: String, forFlush: Boolean = false): CompletableFuture<Unit> {
    val finished = getFinishedStatus(pipelineId)
      ?: return CompletableFuture<Unit>().also {
        it.completeExceptionally(PipelineNotFoundException(pipelineId))
      }
    return if (forFlush) finishedFlush(pipelineId, finished) else rejectFinished(pipelineId, finished)
  }

  private fun rejectFinished(pipelineId: String, finished: StreamingPipelineStatus): CompletableFuture<Unit> =
    CompletableFuture<Unit>().also {
      it.completeExceptionally(
        PipelineNotRunningException(
          pipelineId,
          finished.error?.takeIf { e -> e.isNotBlank() },
          finished.errorCode,
          finished.errorBuffer.takeIf { !finished.error.isNullOrBlank() },
        ),
      )
    }

  fun getStatus(pipelineId: String): StreamingPipelineStatus? {
    return pipelines[pipelineId]?.getStatus() ?: getFinishedStatus(pipelineId)
  }

  private fun finalStatusOf(pipelineId: String, worker: StreamingPipelineWorker): StreamingPipelineStatus =
    try {
      val live = worker.getStatus().copy(isRunning = false)
      // A pipeline that ends after a stop request ends as "stopped": only an error from before the stop counts.
      val stop = stopRequested[pipelineId]
      if (stop == null) {
        live
      } else {
        val before = stop.errorBeforeStop?.takeIf { it.isNotBlank() }
        live.copy(
          error = before,
          errorCode = if (before != null) stop.errorCodeBeforeStop else null,
          errorBuffer = if (before != null) stop.errorBufferBeforeStop else null,
        )
      }
    } catch (_: Exception) {
      StreamingPipelineStatus(
        isRunning = false, chunksProcessed = 0, unitsRead = 0, unitsWritten = 0, error = null,
      )
    }

  /**
   * Drops the pipeline and keeps its final status (the live status, or [finalStatus] when the
   * caller already knows the adjusted one). The status is recorded before the entry goes, so a
   * control call in between finds one or the other.
   */
  fun remove(pipelineId: String, finalStatus: StreamingPipelineStatus? = null) {
    val worker = pipelines[pipelineId] ?: return
    val status = finalStatus ?: finalStatusOf(pipelineId, worker)
    synchronized(finishedPipelines) { finishedPipelines[pipelineId] = status }
    if (pipelines.remove(pipelineId, worker)) worker.release()
  }

  fun clear() {
    pipelines.values.forEach { it.release() }
    pipelines.clear()
    completionCallbacks.clear()
    watchers.values.forEach { LockSupport.unpark(it.thread) }
    stopRequested.clear()
    synchronized(finishedPipelines) { finishedPipelines.clear() }
  }
}
