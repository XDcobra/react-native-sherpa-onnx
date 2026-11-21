package com.sherpaonnx.punctuation.pipeline

import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.facade.SherpaOnnxOnlinePunctuationHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry
import java.util.concurrent.CompletableFuture
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

internal class PunctuationPipelineWorker(
  override val pipelineId: String,
  private val instanceId: String,
  private val inputEntry: LiveTextEntry,
  private val outputEntry: LiveTextEntry,
  private val textInputNormalization: String = PunctuationTextInputNormalization.DEFAULT_MODE,
) : StreamingPipelineWorker {
  @Volatile
  override var isRunning: Boolean = false
    private set

  private val executor = Executors.newSingleThreadExecutor { r ->
    Thread(r, "punctuation-pipeline-$pipelineId").apply { isDaemon = true }
  }

  @Volatile private var chunksProcessed = 0L
  @Volatile private var unitsRead = 0L
  @Volatile private var unitsWritten = 0L
  @Volatile private var error: String? = null

  private var textCursorId: Int = -1
  private var appendListenerToken: Int = -1

  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private val commandQueue = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()
  private val gateKey = SherpaOnnxOnlinePunctuationHelper.gateKey(instanceId)

  /**
   * Once the live input is [LiveTextEntry.State.FINISHED], the worker must not
   * shut down until at least one [PipelineCommand.Flush] has completed while
   * the input is still finished.
   */
  private var postFinishFlushCompleted = false

  private companion object {
    /** Drain size once the input finished: large enough to take every remaining segment. */
    const val MAX_DRAIN_AFTER_FINISH = 1 shl 20
  }

  private sealed class PipelineCommand {
    class Flush(val completion: CompletableFuture<Unit>) : PipelineCommand()
    class Reset(val completion: CompletableFuture<Unit>) : PipelineCommand()
  }

  override fun start() {
    isRunning = true
    textCursorId = inputEntry.createSegmentCursor()
    appendListenerToken = inputEntry.addAppendListener {
      lock.withLock { dataAvailable.signal() }
    }
    executor.submit { runLoop() }
  }

  private fun runLoop() {
    try {
      while (isRunning) {
        processCommands()
        if (!punctuateNextSegments()) {
          if (inputEntry.state == LiveTextEntry.State.FINISHED) {
            if (postFinishFlushCompleted) break
            lock.withLock { dataAvailable.await(50, TimeUnit.MILLISECONDS) }
            continue
          }
          lock.withLock { dataAvailable.await(50, TimeUnit.MILLISECONDS) }
          continue
        }
      }
    } catch (e: Exception) {
      error = e.message ?: "Unknown error in punctuation pipeline"
    } finally {
      if (textCursorId >= 0) inputEntry.releaseSegmentCursor(textCursorId)
      if (appendListenerToken >= 0) inputEntry.removeAppendListener(appendListenerToken)
      synchronized(cmdLock) {
        while (true) {
          val cmd = commandQueue.poll() ?: break
          when (cmd) {
            is PipelineCommand.Flush -> cmd.completion.complete(Unit)
            is PipelineCommand.Reset -> cmd.completion.complete(Unit)
          }
        }
        isRunning = false
      }
      executor.shutdown()
    }
  }

  /**
   * Drains and punctuates the next committed segments; false when none was waiting.
   * The last segment of the input ends with a full stop:
   * - with a segmentation engine: the tail it flushes at the end (`__segmentReason`
   *   "finalize"). It commits that tail after the input is marked finished, so the
   *   drain rule below does not apply to its segments.
   * - without one: the last segment drained once the input finished (the state is read
   *   before the drain, so nothing is committed after it).
   */
  private fun punctuateNextSegments(): Boolean {
    val finishedBeforeDrain = inputEntry.state == LiveTextEntry.State.FINISHED
    val maxCount = if (finishedBeforeDrain) MAX_DRAIN_AFTER_FINISH else 1
    val segments = inputEntry.drainSegments(textCursorId, maxCount)
    if (segments.isEmpty()) return false
    val lastText = segments.indexOfLast { it.text.isNotBlank() }
    val drainedAll = finishedBeforeDrain && segments.size < maxCount
    segments.forEachIndexed { index, segment ->
      if (segment.text.isBlank()) return@forEachIndexed
      val endOfInput =
        isFinalizeSegment(segment.meta) ||
          (drainedAll && index == lastText && !isSegmentationEngineSegment(segment.meta))
      punctuateSegment(segment.text, segment.meta, endOfInput)
      chunksProcessed++
    }
    return true
  }

  private fun isFinalizeSegment(meta: Map<String, Any?>?): Boolean =
    isSegmentationEngineSegment(meta) && meta?.get("__segmentReason") == "finalize"

  private fun isSegmentationEngineSegment(meta: Map<String, Any?>?): Boolean =
    meta?.get("__segmentSource") == "segmentation_engine"

  private fun punctuateSegment(text: String, meta: Map<String, Any?>?, endOfInput: Boolean) {
    val normalized =
      PunctuationTextInputNormalization.normalize(text, textInputNormalization)
    unitsRead += normalized.length
    if (!NativeInstanceGate.beginUse(gateKey)) {
      throw IllegalStateException("Online punctuation instance released: $instanceId")
    }
    val punctuated = try {
      SherpaOnnxOnlinePunctuationHelper.addPunctuationOnlineOrThrow(
        instanceId,
        normalized,
        closeFinalSentence = endOfInput,
      )
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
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
        is PipelineCommand.Flush -> {
          try {
            while (punctuateNextSegments()) { /* drain everything committed so far */ }
            if (inputEntry.state == LiveTextEntry.State.FINISHED) {
              postFinishFlushCompleted = true
            }
            cmd.completion.complete(Unit)
          } catch (e: Exception) {
            cmd.completion.completeExceptionally(e)
          }
        }
        is PipelineCommand.Reset -> {
          try {
            while (inputEntry.drainSegments(textCursorId, 100).isNotEmpty()) { /* skip */ }
            postFinishFlushCompleted = false
            cmd.completion.complete(Unit)
          } catch (e: Exception) {
            cmd.completion.completeExceptionally(e)
          }
        }
      }
    }
  }

  override fun stop() {
    isRunning = false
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
      if (!isRunning) {
        future.complete(Unit)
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
      if (!isRunning) {
        future.complete(Unit)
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
  )

  override fun release() {
    stop()
  }
}
