package com.sherpaonnx.diarization.pipeline

import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.diarization.core.DiarizationErrorCodes
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.livePipeline.PipelineCommand
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.cursorDone
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import java.util.UUID
import java.util.concurrent.CompletableFuture
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs
import com.sherpaonnx.livePipeline.OutputRefusal

class DiarizationStreamingPipelineWorker internal constructor(
  private val instanceId: String,
  private val inputEntry: LiveEntry,
  /**
   * The input's pin and cursor from the start (`LiveStart`): every read goes through it, and the
   * worker's thread closes it once it ran.
   */
  private val input: LiveAudioInput,
  private val outputEntry: LiveSegmentEntry,
  private val chunkSize: Int,
  private val feedNative: (FloatArray) -> HashMap<String, Any>?,
  private val flushNative: () -> HashMap<String, Any>?,
  private val resetNative: () -> Unit,
  private val emitEvent: (type: String, payload: Map<String, Any?>) -> Unit,
) : StreamingPipelineWorker {
  override val pipelineId: String = UUID.randomUUID().toString()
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
    Thread(r, "diarization-pipeline-$pipelineId").apply { isDaemon = true }
  }
  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private var appendListener: ((LiveFramesAppendedEvent) -> Unit)? = null
  private val drainScratch = FloatArray(chunkSize)
  private val pendingCommands = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()
  private val queueDepth = AtomicInteger(0)

  @Volatile private var chunksProcessed = 0L
  @Volatile private var unitsRead = 0L
  @Volatile private var unitsWritten = 0L
  @Volatile private var segmentCount = 0
  @Volatile private var error: String? = null
  @Volatile private var errorCode: String? = null
  @Volatile private var errorBuffer: PipelineErrorBuffer? = null

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  @Volatile private var outputFinalized = false

  /** The segment output, looked at after a refused write (released: fail; finalized: end normally). */
  private val outputs = LiveOutputs(StartCodesId.Diarization, listOf(LiveOutput(LiveBufKind.LIVE_SEG, outputEntry.bufferId)))

  override fun start() {
    resetNative()
    isRunning = true
    loopActive = true
    emitEvent("pipeline.started", emptyMap())
    appendListener = { lock.withLock { dataAvailable.signal() } }
    inputEntry.addAppendListener(appendListener!!)
    try {
      executor.submit { runLoop() }
    } catch (e: Throwable) {
      // The loop never ran: not running, no listener left behind; the original failure wins.
      loopActive = false
      isRunning = false
      try {
        appendListener?.let { inputEntry.removeAppendListener(it) }
      } catch (_: Throwable) {
      }
      appendListener = null
      throw e
    }
  }

  private fun recordFailure(failure: PipelineFailureException) {
    error = failure.message
    errorCode = failure.code
    errorBuffer = failure.errorBuffer
    emitEvent("pipeline.error", mapOf("error" to error, "errorCode" to errorCode))
  }

  private fun runLoop() {
    try {
      while (loopActive) {
        processCommands()
        val n = input.drainInto(drainScratch, 0, chunkSize)
        if (n <= 0) {
          // Finished and read to its end: end normally; released or moved first: fail.
          if (input.cursorDone()) {
            flushInternal()
            break
          }
          lock.withLock { dataAvailable.await(10, TimeUnit.MILLISECONDS) }
          continue
        }
        val chunk = if (n == drainScratch.size) drainScratch else drainScratch.copyOf(n)
        processChunk(chunk)
      }
      emitEvent(
        "pipeline.completed",
        mapOf(
          "chunksProcessed" to chunksProcessed,
          "unitsRead" to unitsRead,
          "unitsWritten" to unitsWritten,
          "segmentCount" to segmentCount,
        )
      )
    } catch (e: NativeOutOfMemoryException) {
      recordFailure(PipelineFailures.outOfMemory(DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, e, "diarization"))
    } catch (e: OutOfMemoryError) {
      recordFailure(PipelineFailures.outOfMemory(DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, e, "diarization"))
    } catch (e: Throwable) {
      // No Error may end the worker thread unreported: the status carries the failure.
      // A refused write: a finalized output ends the pipeline normally, a released one fails it.
      val refusal = outputs.refusal(e)
      if (e is NativeCodedException && e.code == DiarizationErrorCodes.DIARIZATION_INSTANCE_NOT_FOUND) {
        // The engine was destroyed or re-initialized under this worker (the registry closed the id
        // before the stop reaches it): the pipeline ends as stopped, no error.
        StreamingPipelineRegistry.noteStopped(pipelineId)
      } else if (refusal is OutputRefusal.Finalized) {
        outputFinalized = true
      } else {
        val failure = (refusal as? OutputRefusal.Gone)?.failure
          ?: PipelineFailures.classify(e, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, DiarizationErrorCodes.DIARIZATION_FAILED, "diarization")
        recordFailure(failure)
      }
    } finally {
      input.close()
      appendListener?.let { inputEntry.removeAppendListener(it) }
      appendListener = null
      synchronized(cmdLock) {
        while (true) {
          val cmd = pendingCommands.poll() ?: break
          queueDepth.decrementAndGet()
          PipelineFailures.finishFlush(cmd.completion, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, errorCode, error)
        }
        loopActive = false
        isRunning = false
      }
      executor.shutdown()
    }
  }

  private fun processChunk(chunk: FloatArray) {
    chunksProcessed++
    unitsRead += chunk.size

    val result = feedNative(chunk)
    if (result != null) {
      val success = result["success"] as? Boolean ?: false
      if (!success) {
        ProviderErrors.throwIfProviderFailure(result)
        throw nativeFailure(result, "Inference failed")
      }
      handleSegments(result)
    }
  }

  /** Carries the module error code (and the out-of-memory flag) of a failed native result. */
  private fun nativeFailure(result: HashMap<String, Any>, fallback: String): PipelineFailureException {
    val message = result["error"] as? String ?: fallback
    val code = result["errorCode"] as? String
    val outOfMemory = code == DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY ||
      NativeFailures.isOutOfMemory(result)
    return PipelineFailureException(
      code = if (outOfMemory) DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY
      else code ?: DiarizationErrorCodes.DIARIZATION_FAILED,
      message = message,
      fatal = outOfMemory || ProviderErrors.isProviderFailedCode(code),
    )
  }

  private fun flushInternal() {
    val result = flushNative()
    if (result != null) {
      val success = result["success"] as? Boolean ?: false
      if (!success) {
        ProviderErrors.throwIfProviderFailure(result)
        throw nativeFailure(result, "Flush failed")
      }
      handleSegments(result)
    }
  }

  @Suppress("UNCHECKED_CAST")
  private fun handleSegments(result: HashMap<String, Any>) {
    val segments = result["segments"] as? ArrayList<HashMap<String, Any>> ?: return
    val sampleRate = inputEntry.sampleRate
    for (seg in segments) {
      val start = (seg["start"] as? Number)?.toDouble() ?: continue
      val end = (seg["end"] as? Number)?.toDouble() ?: continue
      val speaker = (seg["speaker"] as? Number)?.toInt() ?: 0

      val startSample = (start * sampleRate).toInt().coerceAtLeast(0)
      val endSample = (end * sampleRate).toInt().coerceAtLeast(startSample)
      val durationUs = com.sherpaonnx.segment.pipeline.SegmentRecord.framesToUs(
        (endSample - startSample).toLong(),
        sampleRate,
      )

      outputEntry.appendSegment(
        kind = "diarization",
        sourceAudioBufferId = inputEntry.bufferId,
        startSample = startSample,
        endSample = endSample,
        sampleRate = sampleRate,
        durationUs = durationUs,
        confidence = null,
        payloadJson = """{"source":"diarization","speaker":$speaker}""",
      )
      segmentCount++
      unitsWritten++
    }
  }

  override fun flush(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(future, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, errorCode, error)
        return future
      }
      queueDepth.incrementAndGet()
      pendingCommands.offer(PipelineCommand.Flush(future))
    }
    lock.withLock { dataAvailable.signal() }
    return future
  }

  override fun reset(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(future, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, errorCode, error)
        return future
      }
      queueDepth.incrementAndGet()
      pendingCommands.offer(PipelineCommand.Reset(future))
    }
    lock.withLock { dataAvailable.signal() }
    return future
  }

  override fun stop() {
    // Always join so unload/release cannot race the worker finally block.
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

  override fun release() {
    stop()
  }

  override fun getStatus(): StreamingPipelineStatus {
    return StreamingPipelineStatus(
      isRunning = isRunning,
      chunksProcessed = chunksProcessed,
      unitsRead = unitsRead,
      unitsWritten = unitsWritten,
      error = error,
      errorCode = errorCode,
      outputFinalized = outputFinalized,
      errorBuffer = errorBuffer,
    )
  }

  private fun processCommands() {
    while (true) {
      val cmd = pendingCommands.poll() ?: break
      queueDepth.decrementAndGet()
      when (cmd) {
        is PipelineCommand.Flush -> PipelineFailures.completeFlush(
          cmd.completion, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, "diarization", stopOnFailure = true,
        ) {
          flushInternal()
        }
        is PipelineCommand.Reset -> PipelineFailures.completeReset(
          cmd.completion, DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY, "diarization", stopOnFailure = true,
        ) {
          resetNative()
        }
      }
    }
  }
}
