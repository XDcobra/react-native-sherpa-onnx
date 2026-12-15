package com.sherpaonnx.livePipeline

import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.segment.engine.SegmentationEngineRegistry
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.text.pipeline.LiveTextEntry
import com.sherpaonnx.text.pipeline.TextSegment
import java.util.concurrent.CompletableFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.thread
import kotlin.concurrent.withLock

sealed class CommittedSegmentRef {
  data class Speech(
    val sourceAudioBufferId: String,
    val startSample: Int,
    val endSample: Int,
    val sampleRate: Int,
    /** Segment length in µs. */
    val durationUs: Long,
    val segmentId: String,
    val segmentIndex: Int,
    val payloadJson: String?,
    val confidence: Double? = null,
  ) : CommittedSegmentRef()

  data class Text(
    val text: String,
    val segmentId: String,
    val segmentIndex: Int,
    val startOffset: Int,
    val endOffset: Int,
    val source: String,
    val meta: Map<String, Any?>?,
  ) : CommittedSegmentRef()
}

/**
 * Thrown from [OfflineLivePipelineWorker.onSegmentCommitted] for a failure that carries a
 * module error code. The worker stores [code] and the message as the pipeline error. A
 * [fatal] failure also ends the pipeline: the remaining segments are not processed.
 */
internal class PipelineFailureException(
  val code: String,
  message: String,
  val fatal: Boolean = false,
  cause: Throwable? = null,
  /** The buffer the failure names (an output that went away), for the completion's userInfo. */
  val errorBuffer: PipelineErrorBuffer? = null,
) : RuntimeException(message, cause)

internal abstract class OfflineLivePipelineWorker(
  override val pipelineId: String,
  protected val attachedSegmentationEngineId: String,
  private val audioInput: AudioInput?,
  private val textInput: TextInput?,
  private val detachEngine: (String, Boolean) -> Unit = SegmentationEngineRegistry::detachEngine,
  private val logFlush: (String) -> Unit = { android.util.Log.i("SherpaOnnx:slid-dbg", it) },
) : StreamingPipelineWorker {

  data class AudioInput(
    val liveAudioEntry: LiveEntry,
    val liveSegmentEntry: LiveSegmentEntry,
    /**
     * The pin of the start (`LiveStart`): sample reads and the input's state go through it, so a
     * finished recording stays readable after its id is released or moved. The worker's thread
     * closes it when it ends; until the worker ran, the start's lease owns it.
     */
    val audio: LiveAudioInput,
  )

  data class TextInput(
    val liveTextEntry: LiveTextEntry,
    /**
     * The live segment buffer of the start, when the module has one: watched like the inputs (a
     * release while the pipeline runs fails it, as on iOS, which drains it).
     */
    val liveSegmentEntry: LiveSegmentEntry? = null,
  )

  private val running = AtomicBoolean(false)
  private val stopRequested = AtomicBoolean(false)
  private val segmentationDetached = AtomicBoolean(false)
  private val releaseLock = Any()
  private var released = false

  private val workerThreadLock = ReentrantLock()
  private val dataAvailable = workerThreadLock.newCondition()

  private val cmdLock = Any()
  private val commandQueue = ArrayDeque<PipelineCommand>()

  @Volatile
  private var workerThread: Thread? = null
  @Volatile
  private var error: String? = null
  @Volatile
  private var errorCode: String? = null
  @Volatile
  private var errorBuffer: PipelineErrorBuffer? = null
  @Volatile
  private var failedFatally = false
  /** An output buffer was finalized while the pipeline ran: it ends normally (reason outputFinalized). */
  @Volatile
  private var outputFinalized = false
  @Volatile
  private var chunksProcessed: Long = 0L
  @Volatile
  private var unitsRead: Long = 0L
  @Volatile
  private var unitsWritten: Long = 0L

  private var audioCursorId: Int? = null
  private var textCursorId: Int? = null
  private var audioCommitListenerToken: Int? = null
  private var textCommitListenerToken: Int? = null

  /** The module's out-of-memory code, stored as the pipeline error code on an out-of-memory failure. */
  protected abstract val outOfMemoryCode: String

  /** The module's run code for a failed segment (transcribe, generate, tag, ...). */
  protected abstract val failureCode: String

  /** Short feature name for default error messages, for example `speech-to-text`. */
  protected abstract val featureName: String

  /** True for a module-typed out-of-memory throwable beyond the shared native and Java cases. */
  protected open fun isModuleOutOfMemory(e: Throwable): Boolean = false

  /**
   * True when [e] says the engine of the pipeline is gone (destroyed or re-initialized under the
   * worker: the registry closed the id before the stop reaches it). The worker then ends quietly
   * as stopped (no error, completion reason `stopped`), the same as every live worker.
   */
  protected open fun isEngineGone(e: Throwable): Boolean = false

  protected abstract fun onSegmentCommitted(segment: CommittedSegmentRef)

  /**
   * The module's live outputs. After a refused write ([PipelineFailures.isOutputWriteFailure], or
   * an append that answered BUFFER_FINALIZED) the worker looks at them: a released (or moved)
   * output fails the pipeline with the module's code and the buffer in userInfo (fatal), a
   * finalized one ends it normally (reason `outputFinalized`), the same rule as every pipeline.
   */
  protected abstract fun liveOutputs(): LiveOutputs

  /** Ends the pipeline because an output is finalized: no error, no later segment. */
  private fun endOnOutputFinalized() {
    outputFinalized = true
    stop()
  }

  /**
   * Ends the pipeline after an append into an output answered BUFFER_FINALIZED: failed when the
   * output went away, else normally (reason `outputFinalized`); no later segment runs.
   */
  protected fun endOnRefusedOutput() {
    val refusal = liveOutputs().look()
    if (refusal is OutputRefusal.Gone) {
      failFatally(refusal.failure)
    } else {
      // Finalized (or a refusal that found the output still recording: as before, a normal end).
      endOnOutputFinalized()
    }
  }

  private fun failFatally(failure: PipelineFailureException) {
    recordFailure(failure)
    failedFatally = true
    stop()
  }

  protected fun addUnitsWritten(units: Long) {
    if (units <= 0) return
    unitsWritten += units
  }

  /**
   * True once [stop] (or [release]) was requested. Safe to read from any thread, also from a
   * native callback inside [onSegmentCommitted], so a long-running step can end early.
   */
  protected val isStopRequested: Boolean
    get() = stopRequested.get()

  protected open fun onRelease() = Unit

  override val isRunning: Boolean
    get() = running.get()

  override fun start() {
    if (!running.compareAndSet(false, true)) return

    try {
      audioCursorId = audioInput?.liveSegmentEntry?.createSegmentCursor()
      textCursorId = textInput?.liveTextEntry?.createSegmentCursor()
      attachCommitListeners()
      startWorkerThread()
    } catch (e: Throwable) {
      // A start that failed leaves nothing running: not running, no listener, no cursor. A failing
      // undo step never replaces the original failure.
      running.set(false)
      try {
        detachCommitListeners()
      } catch (_: Throwable) {
      }
      try {
        releaseCursors()
      } catch (_: Throwable) {
      }
      throw e
    }
  }

  private fun startWorkerThread() {
    workerThread = thread(name = "OfflineLivePipelineWorker-$pipelineId", isDaemon = true) {
      try {
        runLoop()
      } catch (e: NativeOutOfMemoryException) {
        recordFailure(PipelineFailures.outOfMemory(outOfMemoryCode, e, featureName))
      } catch (e: OutOfMemoryError) {
        recordFailure(PipelineFailures.outOfMemory(outOfMemoryCode, e, featureName))
      } catch (e: Throwable) {
        // No Error may end this thread unreported: the status carries the failure (an input that
        // went away keeps its code: classify returns a PipelineFailureException as it is).
        // A fatal segment in the flush tail already recorded its failure.
        if (!failedFatally) recordFailure(classify(e))
      } finally {
        // Only this thread reads through the pin: it lets go of it once nothing reads any more.
        try {
          audioInput?.audio?.close()
        } catch (_: Throwable) {
        }
        // Complete any commands that arrived after runLoop drained the queue but
        // before running flipped false — otherwise flush()/reset() hang forever.
        synchronized(cmdLock) {
          while (commandQueue.isNotEmpty()) {
            PipelineFailures.finishFlush(commandQueue.removeFirst().completion, outOfMemoryCode, errorCode, error)
          }
          running.set(false)
        }
      }
    }
  }

  override fun stop() {
    if (!stopRequested.compareAndSet(false, true)) return
    workerThreadLock.withLock { dataAvailable.signalAll() }
  }

  override fun flush(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      // Mic stop: finalize often finishes the worker before JS calls flush().
      // Queuing after runLoop exit would hang the CompletableFuture forever.
      if (!running.get()) {
        logFlush("lifecycle.worker.flush.shortCircuit pipelineId=$pipelineId reason=not_running")
        PipelineFailures.finishFlush(future, outOfMemoryCode, errorCode, error)
        return future
      }
      commandQueue.addLast(PipelineCommand.Flush(future))
    }
    logFlush("lifecycle.worker.flush.queued pipelineId=$pipelineId")
    workerThreadLock.withLock { dataAvailable.signalAll() }
    return future
  }

  override fun reset(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!running.get()) {
        PipelineFailures.finishFlush(future, outOfMemoryCode, errorCode, error)
        return future
      }
      commandQueue.addLast(PipelineCommand.Reset(future))
    }
    workerThreadLock.withLock { dataAvailable.signalAll() }
    return future
  }

  override fun getStatus(): StreamingPipelineStatus = StreamingPipelineStatus(
    isRunning = running.get(),
    chunksProcessed = chunksProcessed,
    unitsRead = unitsRead,
    unitsWritten = unitsWritten,
    error = error,
    errorCode = errorCode,
    outputFinalized = outputFinalized,
    errorBuffer = errorBuffer,
  )

  override fun release() {
    // The stop path and the completion watcher can both release the same worker: tear down once;
    // a second concurrent caller waits here until the first one finished.
    synchronized(releaseLock) {
      if (released) return
      released = true
      releaseOnce()
    }
  }

  private fun releaseOnce() {
    android.util.Log.i(
      "SherpaOnnx:slid-dbg",
      "lifecycle.worker.release.enter pipelineId=$pipelineId " +
        "alive=${workerThread?.isAlive} running=${running.get()} " +
        "thread=${Thread.currentThread().name}",
    )
    stop()
    detachCommitListeners()
    releaseCursors()
    detachSegmentationEngineSafe(flushFinal = false)
    onRelease()
    workerThread?.let { thread ->
      if (thread !== Thread.currentThread()) {
        try {
          val t0 = android.os.SystemClock.uptimeMillis()
          thread.join(2_000)
          val stillAlive = thread.isAlive
          android.util.Log.i(
            "SherpaOnnx:slid-dbg",
            "lifecycle.worker.release.join pipelineId=$pipelineId stillAlive=$stillAlive " +
              "waitedMs=${android.os.SystemClock.uptimeMillis() - t0}",
          )
          if (stillAlive) {
            android.util.Log.w(
              "SherpaOnnx:slid-dbg",
              "JOIN_TIMEOUT pipelineId=$pipelineId worker still alive after 2000ms",
            )
          }
        } catch (_: InterruptedException) {
        }
      }
    }
    android.util.Log.i(
      "SherpaOnnx:slid-dbg",
      "lifecycle.worker.release.leave pipelineId=$pipelineId",
    )
  }

  private fun flushSegmentationEngineIfActive() {
    if (segmentationDetached.get()) return
    try {
      SegmentationEngineRegistry.flushEngine(attachedSegmentationEngineId)
    } catch (e: Exception) {
      if (PipelineFailures.isOutOfMemory(e, outOfMemoryCode)) throw e
    }
  }

  private fun runLoop() {
    while (!stopRequested.get()) {
      processCommands()
      if (failedFatally || outputFinalized) break

      var drained = drainNextSegment()
      // Nothing to read: an input that went away fails the pipeline instead of being waited for.
      if (drained == null) throwIfInputGone()
      if (drained == null && isInputFinalized()) {
        flushSegmentationEngineIfActive()
        drained = drainNextSegment()
        if (drained == null) {
          break
        }
      } else if (drained == null) {
        workerThreadLock.withLock {
          dataAvailable.await(100, TimeUnit.MILLISECONDS)
        }
        continue
      }

      processDrained(drained)
      if (failedFatally || outputFinalized) break
    }

    drainTail()
    drainRemainingCommands()
  }

  private fun processCommands() {
    while (true) {
      val cmd = synchronized(cmdLock) {
        if (commandQueue.isEmpty()) null else commandQueue.removeFirst()
      } ?: return

      when (cmd) {
        is PipelineCommand.Flush -> PipelineFailures.completeFlush(cmd.completion, outOfMemoryCode, featureName) {
          detachSegmentationEngineSafe(flushFinal = true)
          drainTail()
          if (errorCode == outOfMemoryCode) {
            throw PipelineFailureException(outOfMemoryCode, error ?: "Not enough memory for $featureName", fatal = true)
          }
        }
        is PipelineCommand.Reset -> PipelineFailures.completeReset(cmd.completion, outOfMemoryCode, featureName) {
          // Per sub-02 OQ-2.4, reset is intentionally a no-op in the shared base.
        }
      }
    }
  }

  private fun drainTail() {
    while (!failedFatally && !outputFinalized) {
      val drained = drainNextSegment() ?: return
      processDrained(drained)
    }
  }

  /** Runs one segment; a failure is stored as the pipeline error (with its code, if any). */
  private fun processDrained(drained: DrainedSegment) {
    try {
      onSegmentCommitted(drained.segment)
      chunksProcessed += 1
      unitsRead += drained.unitsRead
    } catch (e: NativeOutOfMemoryException) {
      failFatally(PipelineFailures.outOfMemory(outOfMemoryCode, e, featureName))
    } catch (e: OutOfMemoryError) {
      failFatally(PipelineFailures.outOfMemory(outOfMemoryCode, e, featureName))
    } catch (e: Throwable) {
      if (isEngineGone(e)) {
        StreamingPipelineRegistry.noteStopped(pipelineId)
        failedFatally = true  // no later segment runs; no error is recorded
        stop()
        return
      }
      // A refused write: a released output fails the pipeline, a finalized one ends it normally.
      when (val refusal = liveOutputs().refusal(e)) {
        is OutputRefusal.Gone -> {
          failFatally(refusal.failure)
          return
        }
        OutputRefusal.Finalized -> {
          endOnOutputFinalized()
          return
        }
        OutputRefusal.None -> if (PipelineFailures.isOutputWriteFailure(e) && outputFinalized) {
          endOnOutputFinalized()
          return
        }
      }
      val failure = classify(e)
      recordFailure(failure)
      if (failure.fatal) {
        failedFatally = true
        stop()
      }
    }
  }

  private fun classify(e: Throwable): PipelineFailureException = PipelineFailures.classify(
    e,
    outOfMemoryCode = outOfMemoryCode,
    failureCode = failureCode,
    feature = featureName,
    outOfMemory = PipelineFailures.isOutOfMemory(e, outOfMemoryCode) || isModuleOutOfMemory(e),
  )

  private fun recordFailure(failure: PipelineFailureException) {
    errorCode = failure.code
    error = failure.message
    errorBuffer = failure.errorBuffer
  }

  protected open fun drainNextSegment(): DrainedSegment? {
    val localAudioCursor = audioCursorId
    if (audioInput != null && localAudioCursor != null) {
      val next = audioInput.liveSegmentEntry.drainSegments(localAudioCursor, 1).firstOrNull()
      if (next != null) {
        val record = next.record
        return DrainedSegment(
          segment = CommittedSegmentRef.Speech(
            sourceAudioBufferId = record.sourceAudioBufferId,
            startSample = record.startSample,
            endSample = record.endSample,
            sampleRate = record.sampleRate,
            durationUs = record.durationUs,
            segmentId = next.segmentId,
            segmentIndex = next.segmentIndex,
            payloadJson = record.payloadJson,
            confidence = record.confidence,
          ),
          unitsRead = (record.endSample - record.startSample).coerceAtLeast(0).toLong(),
        )
      }
    }

    val localTextCursor = textCursorId
    if (textInput != null && localTextCursor != null) {
      val next = textInput.liveTextEntry.drainSegments(localTextCursor, 1).firstOrNull()
      if (next != null) {
        val offsetEnd = next.text.length
        return DrainedSegment(
          segment = CommittedSegmentRef.Text(
            text = next.text,
            segmentId = "txtseg_${textInput.liveTextEntry.bufferId}_${next.segmentIndex}",
            segmentIndex = next.segmentIndex,
            startOffset = 0,
            endOffset = offsetEnd,
            source = next.source,
            meta = next.meta,
          ),
          unitsRead = next.text.length.toLong(),
        )
      }
    }

    return null
  }

  private fun drainRemainingCommands() {
    while (true) {
      val cmd = synchronized(cmdLock) {
        if (commandQueue.isEmpty()) null else commandQueue.removeFirst()
      } ?: return

      PipelineFailures.finishFlush(cmd.completion, outOfMemoryCode, errorCode, error, stopped = true)
    }
  }

  /**
   * @throws PipelineFailureException ([LiveInputGone]) when a live input (audio or text in, then
   *   the segment buffer) was released, or the audio moved, before the pipeline read it.
   */
  private fun throwIfInputGone() {
    if (audioInput != null && audioInput.audio.inputState() < 0) {
      throw LiveInputGone.audio(audioInput.audio.bufferId)
    }
    if (textInput != null && textInput.liveTextEntry.state == LiveTextEntry.State.GONE) {
      throw LiveInputGone.text(textInput.liveTextEntry.bufferId)
    }
    val segments = audioInput?.liveSegmentEntry ?: textInput?.liveSegmentEntry
    if (segments != null && segments.state == LiveSegmentEntry.State.GONE) {
      throw LiveInputGone.segment(segments.bufferId)
    }
  }

  private fun isInputFinalized(): Boolean {
    if (audioInput != null) {
      // Through the pin: a finished recording stays finished after its id goes.
      return audioInput.audio.inputState() == 1
    }
    if (textInput != null) {
      return textInput.liveTextEntry.state == LiveTextEntry.State.FINISHED
    }
    return true
  }

  private fun attachCommitListeners() {
    audioInput?.let { input ->
      val token = input.liveSegmentEntry.addCommitListener { _, _, _ ->
        workerThreadLock.withLock { dataAvailable.signalAll() }
      }
      audioCommitListenerToken = token
    }

    textInput?.let { input ->
      val token = input.liveTextEntry.addCommitListener { _: TextSegment ->
        workerThreadLock.withLock { dataAvailable.signalAll() }
      }
      textCommitListenerToken = token
    }
  }

  private fun detachCommitListeners() {
    audioInput?.let { input ->
      audioCommitListenerToken?.let { token ->
        input.liveSegmentEntry.removeCommitListener(token)
      }
      audioCommitListenerToken = null
    }

    textInput?.let { input ->
      textCommitListenerToken?.let { token ->
        input.liveTextEntry.removeCommitListener(token)
      }
      textCommitListenerToken = null
    }
  }

  private fun releaseCursors() {
    audioInput?.let { input ->
      audioCursorId?.let { cursor -> input.liveSegmentEntry.releaseSegmentCursor(cursor) }
      audioCursorId = null
    }

    textInput?.let { input ->
      textCursorId?.let { cursor -> input.liveTextEntry.releaseSegmentCursor(cursor) }
      textCursorId = null
    }
  }

  private fun detachSegmentationEngineSafe(flushFinal: Boolean) {
    if (!segmentationDetached.compareAndSet(false, true)) return
    try {
      detachEngine(attachedSegmentationEngineId, flushFinal)
    } catch (e: NativeOutOfMemoryException) {
      if (flushFinal) throw e
    } catch (e: Exception) {
      if (flushFinal && PipelineFailures.isOutOfMemory(e, outOfMemoryCode)) throw e
    }
  }

  protected data class DrainedSegment(
    val segment: CommittedSegmentRef,
    val unitsRead: Long,
  )
}
