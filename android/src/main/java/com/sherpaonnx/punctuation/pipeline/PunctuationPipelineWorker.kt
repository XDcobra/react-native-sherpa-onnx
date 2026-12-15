package com.sherpaonnx.punctuation.pipeline

import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.livePipeline.PipelineCommand
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.livePipeline.inputDone
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.facade.SherpaOnnxOnlinePunctuationHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry
import java.util.concurrent.CompletableFuture
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs
import com.sherpaonnx.livePipeline.OutputRefusal

internal class PunctuationPipelineWorker(
  override val pipelineId: String,
  private val instanceId: String,
  private val inputEntry: LiveTextEntry,
  /** The input segment cursor the start opened (`LiveStart`); the worker releases it once it ran. */
  inputCursorId: Int,
  private val outputEntry: LiveTextEntry,
  private val textInputNormalization: String = PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
) : StreamingPipelineWorker {
  @Volatile
  override var isRunning: Boolean = false
    private set

  /**
   * The loop runs while this is set; [stop] and an end from inside the loop clear it. [isRunning]
   * stays true until the worker thread really ended (its finally block), so the registry, the
   * busy check and the replace wait never see a thread that still uses the engine as ended.
   */
  @Volatile private var loopActive = false

  private val executor = Executors.newSingleThreadExecutor { r ->
    Thread(r, "punctuation-pipeline-$pipelineId").apply { isDaemon = true }
  }

  @Volatile private var chunksProcessed = 0L
  @Volatile private var unitsRead = 0L
  @Volatile private var unitsWritten = 0L
  @Volatile private var error: String? = null
  @Volatile private var errorCode: String? = null
  @Volatile private var errorBuffer: PipelineErrorBuffer? = null

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  @Volatile private var outputFinalized = false

  /** The text output, looked at after a refused write (released: fail; finalized: end normally). */
  private val outputs = LiveOutputs(StartCodesId.Punctuation, listOf(LiveOutput(LiveBufKind.LIVE_TEXT, outputEntry.bufferId)))

  private var textCursorId: Int = inputCursorId
  private var appendListenerToken: Int = -1

  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private val commandQueue = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()

  /**
   * Once the live input is [LiveTextEntry.State.FINISHED], the worker must not
   * shut down until at least one [PipelineCommand.Flush] has completed while
   * the input is still finished.
   */
  private var postFinishFlushCompleted = false

  override fun start() {
    isRunning = true
    loopActive = true
    appendListenerToken = inputEntry.addAppendListener {
      lock.withLock { dataAvailable.signal() }
    }
    try {
      executor.submit { runLoop() }
    } catch (e: Throwable) {
      // The loop never ran: not running, no listener left behind; the original failure wins.
      loopActive = false
      isRunning = false
      try {
        if (appendListenerToken >= 0) inputEntry.removeAppendListener(appendListenerToken)
      } catch (_: Throwable) {
      }
      appendListenerToken = -1
      throw e
    }
  }

  private fun recordFailure(failure: PipelineFailureException) {
    error = failure.message
    errorCode = failure.code
    errorBuffer = failure.errorBuffer
  }

  private fun runLoop() {
    try {
      while (loopActive) {
        processCommands()
        if (!punctuateNextSegment()) {
          // A released input fails the pipeline instead of being waited for.
          if (inputEntry.inputDone()) {
            if (postFinishFlushCompleted) break
            lock.withLock { dataAvailable.await(50, TimeUnit.MILLISECONDS) }
            continue
          }
          lock.withLock { dataAvailable.await(50, TimeUnit.MILLISECONDS) }
          continue
        }
      }
    } catch (e: NativeOutOfMemoryException) {
      recordFailure(PipelineFailures.outOfMemory(PunctuationErrorCodes.OUT_OF_MEMORY, e, "punctuation"))
    } catch (e: OutOfMemoryError) {
      recordFailure(PipelineFailures.outOfMemory(PunctuationErrorCodes.OUT_OF_MEMORY, e, "punctuation"))
    } catch (e: Throwable) {
      // No Error may end the worker thread unreported: the status carries the failure.
      val refusal = outputs.refusal(e)
      if (e is NativeCodedException && e.code == PunctuationErrorCodes.NOT_FOUND) {
        // The engine was destroyed or re-initialized under this worker (the registry closed the id
        // before the stop reaches it): the pipeline ends as stopped, no error.
        StreamingPipelineRegistry.noteStopped(pipelineId)
      } else if (refusal is OutputRefusal.Finalized) {
        // A refused write: a finalized output ends the pipeline normally, a released one fails it.
        outputFinalized = true
      } else {
        val failure = (refusal as? OutputRefusal.Gone)?.failure
          ?: PipelineFailures.classify(e, PunctuationErrorCodes.OUT_OF_MEMORY, PunctuationErrorCodes.PIPELINE_FAILED, "punctuation")
        recordFailure(failure)
      }
    } finally {
      if (textCursorId >= 0) inputEntry.releaseSegmentCursor(textCursorId)
      if (appendListenerToken >= 0) inputEntry.removeAppendListener(appendListenerToken)
      synchronized(cmdLock) {
        while (true) {
          val cmd = commandQueue.poll() ?: break
          PipelineFailures.finishFlush(cmd.completion, PunctuationErrorCodes.OUT_OF_MEMORY, errorCode, error)
        }
        loopActive = false
        isRunning = false
      }
      executor.shutdown()
    }
  }

  /**
   * Drains and punctuates the next committed segment; false when none was waiting.
   * The model sees one segment at a time and rarely marks its last word ("... go running",
   * "... yesterday,"), so a segment the segmentation engine cut at a sentence boundary
   * (`__segmentReason` "punctuation") or flushed at the end of the input ("finalize") is
   * closed with a full stop. Length-limit cuts and segments from other producers (e.g.
   * streaming STT endpoints) keep the model output as is.
   */
  private fun punctuateNextSegment(): Boolean {
    val segments = inputEntry.drainSegments(textCursorId, 1)
    if (segments.isEmpty()) return false
    val segment = segments[0]
    if (segment.text.isNotBlank()) {
      punctuateSegment(segment.text, segment.meta, closesSentence(segment.meta))
      chunksProcessed++
    }
    return true
  }

  private fun closesSentence(meta: Map<String, Any?>?): Boolean {
    if (meta?.get("__segmentSource") != "segmentation_engine") return false
    val reason = meta?.get("__segmentReason")
    return reason == "punctuation" || reason == "finalize"
  }

  private fun punctuateSegment(text: String, meta: Map<String, Any?>?, closeSentence: Boolean) {
    val normalized =
      PunctuationTextInputNormalization.normalize(
        text,
        textInputNormalization,
        PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
      )
    unitsRead += normalized.length
    // One native lease per call: a re-init or destroy of the instance stops this pipeline first
    // (the registry's quiesce step) and waits for the call that runs.
    val punctuated = SherpaOnnxOnlinePunctuationHelper.addPunctuationOnlineOrThrow(
      instanceId,
      normalized,
      closeFinalSentence = closeSentence,
    )
    val outMeta = mutableMapOf<String, Any?>(
      "__segmentReason" to "punctuation",
      "__segmentSource" to "segmentation_engine",
      "__segmentCreatedAtMs" to System.currentTimeMillis(),
    )
    meta?.forEach { (key, value) ->
      if (!outMeta.containsKey(key)) outMeta[key] = value
    }
    outputEntry.commitSegment(
      text = punctuated,
      source = "punctuation_stream",
      meta = outMeta,
    )
    unitsWritten += punctuated.length
  }

  private fun processCommands() {
    while (true) {
      val cmd = commandQueue.poll() ?: return
      when (cmd) {
        is PipelineCommand.Flush -> PipelineFailures.completeFlush(
          cmd.completion, PunctuationErrorCodes.OUT_OF_MEMORY, "punctuation",
        ) {
          while (punctuateNextSegment()) { /* drain everything committed so far */ }
          if (inputEntry.state == LiveTextEntry.State.FINISHED) {
            postFinishFlushCompleted = true
          }
        }
        is PipelineCommand.Reset -> PipelineFailures.completeReset(
          cmd.completion, PunctuationErrorCodes.OUT_OF_MEMORY, "punctuation",
        ) {
          while (inputEntry.drainSegments(textCursorId, 100).isNotEmpty()) { /* skip */ }
          postFinishFlushCompleted = false
        }
      }
    }
  }

  override fun stop() {
    loopActive = false
    lock.withLock { dataAvailable.signal() }
    if (!executor.isShutdown) {
      executor.shutdown()
    }
    if (!executor.isTerminated) {
      if (!executor.awaitTermination(5, TimeUnit.SECONDS)) {
        executor.shutdownNow()
        executor.awaitTermination(2, TimeUnit.SECONDS)
      }
    }
  }

  override fun flush(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(future, PunctuationErrorCodes.OUT_OF_MEMORY, errorCode, error)
        return future
      }
      commandQueue.put(PipelineCommand.Flush(future))
    }
    lock.withLock { dataAvailable.signal() }
    return future
  }

  override fun reset(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(future, PunctuationErrorCodes.OUT_OF_MEMORY, errorCode, error)
        return future
      }
      commandQueue.put(PipelineCommand.Reset(future))
    }
    lock.withLock { dataAvailable.signal() }
    return future
  }

  override fun getStatus() = StreamingPipelineStatus(
    isRunning = isRunning,
    chunksProcessed = chunksProcessed,
    unitsRead = unitsRead,
    unitsWritten = unitsWritten,
    error = error,
    errorCode = errorCode,
    outputFinalized = outputFinalized,
    errorBuffer = errorBuffer,
  )

  override fun release() {
    stop()
  }
}
