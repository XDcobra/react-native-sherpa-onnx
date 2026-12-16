package com.sherpaonnx.vad.pipeline

import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.livePipeline.PipelineCommand
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.cursorDone
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.vad.core.VadErrorCodes
import com.sherpaonnx.vad.core.VadInstanceConfig
import com.sherpaonnx.vad.core.toSegmentSample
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

/**
 * Live VAD worker aligned with iOS: rebuffer to windowSize → AcceptWaveform →
 * IsSpeechDetected → PopSegments → Flush on end.
 */
class VadPipelineWorker internal constructor(
  private val instanceId: String,
  private val inputEntry: LiveEntry,
  /**
   * The input's pin and cursor from the start (`LiveStart`): every read goes through it, and the
   * worker's thread closes it once it ran.
   */
  private val input: LiveAudioInput,
  private val outputEntry: LiveSegmentEntry,
  private val config: VadInstanceConfig,
  private val chunkSize: Int,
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
    Thread(r, "vad-pipeline-$pipelineId").apply { isDaemon = true }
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
  @Volatile private var error: String? = null
  @Volatile private var errorCode: String? = null
  @Volatile private var errorBuffer: PipelineErrorBuffer? = null

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  @Volatile private var outputFinalized = false

  /** The segment output, looked at after a refused write (released: fail; finalized: end normally). */
  private val outputs = LiveOutputs(StartCodesId.Vad, listOf(LiveOutput(LiveBufKind.LIVE_SEG, outputEntry.bufferId)))
  @Volatile private var speech = false

  private var speechDurationUs = 0L
  private var segmentCount = 0
  private val vadFrameSize = config.windowSize.coerceAtLeast(1)
  private var pendingVadSamples = FloatArray(0)

  override fun start() {
    // Every runtime call leases the engine natively (an id without a usable engine throws coded).
    config.runtime.reset()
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
    val provider = StreamingPipelineEvents.errorProviderOf(errorCode, error)
    emitEvent(
      "pipeline.error",
      mapOf("error" to error, "errorCode" to errorCode) + (provider?.let { mapOf("errorProvider" to it) } ?: emptyMap()),
    )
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
      emitCompleted()
    } catch (e: NativeOutOfMemoryException) {
      recordFailure(PipelineFailures.outOfMemory(VadErrorCodes.OUT_OF_MEMORY, e, "voice activity detection"))
    } catch (e: OutOfMemoryError) {
      recordFailure(PipelineFailures.outOfMemory(VadErrorCodes.OUT_OF_MEMORY, e, "voice activity detection"))
    } catch (e: Throwable) {
      // No Error may end the worker thread unreported: the status carries the failure.
      // A refused write: a finalized output ends the pipeline normally, a released one fails it.
      val refusal = outputs.refusal(e)
      if (refusal is OutputRefusal.Finalized) {
        outputFinalized = true
        // An output finalized under the pipeline ends it normally: the summary is sent like
        // after any other normal end, so the JS handle does not wait for it.
        try {
          emitCompleted()
        } catch (_: Throwable) {
        }
      } else {
        val failure = (refusal as? OutputRefusal.Gone)?.failure
          ?: PipelineFailures.classify(e, VadErrorCodes.OUT_OF_MEMORY, VadErrorCodes.INTERNAL_ERROR, "voice activity detection")
        recordFailure(failure)
      }
    } finally {
      input.close()
      appendListener?.let { inputEntry.removeAppendListener(it) }
      appendListener = null
      synchronized(cmdLock) {
        while (true) {
          val cmd = pendingCommands.poll() ?: break
          queueDepth.updateAndGet { (it - 1).coerceAtLeast(0) }
          PipelineFailures.finishFlush(cmd.completion, VadErrorCodes.OUT_OF_MEMORY, errorCode, error)
        }
        loopActive = false
        isRunning = false
      }
      executor.shutdown()
    }
  }

  private fun emitCompleted() {
    emitEvent(
      "pipeline.completed",
      mapOf(
        "chunksProcessed" to chunksProcessed,
        "unitsRead" to unitsRead,
        "unitsWritten" to unitsWritten,
        "segmentCount" to segmentCount,
        "speechDurationUs" to speechDurationUs,
      )
    )
  }

  private fun processChunk(chunk: FloatArray) {
    val merged = FloatArray(pendingVadSamples.size + chunk.size)
    pendingVadSamples.copyInto(merged, 0, 0, pendingVadSamples.size)
    chunk.copyInto(merged, pendingVadSamples.size, 0, chunk.size)
    var offset = 0
    while (offset + vadFrameSize <= merged.size) {
      val frame = merged.copyOfRange(offset, offset + vadFrameSize)
      processVadFrame(frame)
      offset += vadFrameSize
    }
    pendingVadSamples = if (offset < merged.size) {
      merged.copyOfRange(offset, merged.size)
    } else {
      FloatArray(0)
    }
    chunksProcessed++
    unitsRead += chunk.size
    emitEvent(
      "pipeline.progress",
      mapOf(
        "chunksProcessed" to chunksProcessed,
        "unitsRead" to unitsRead,
        "unitsWritten" to unitsWritten,
        "queueDepth" to queueDepth.get(),
      )
    )
  }

  private fun processVadFrame(frame: FloatArray) {
    config.runtime.acceptWaveform(frame)
    val detected = config.runtime.isSpeechDetected()
    if (detected != speech) {
      speech = detected
      emitEvent("vad.stateChanged", mapOf("isSpeechDetected" to speech))
    }
    appendDetectedSegments()
  }

  private fun appendDetectedSegments() {
    val segments = config.runtime.popSegments()
    for (segment in segments) {
      val confidence = 1.0
      outputEntry.appendSegment(
        kind = "speech",
        sourceAudioBufferId = inputEntry.bufferId,
        startSample = segment.startSample.toSegmentSample(),
        endSample = segment.endSample.toSegmentSample(),
        sampleRate = config.sampleRate,
        durationUs = segment.durationUs,
        confidence = confidence,
        payloadJson = """{"source":"vad","engine":"vad","decision":"model","score":$confidence}""",
      )
      unitsWritten++
      segmentCount++
      speechDurationUs += segment.durationUs
    }
  }

  private fun flushInternal() {
    if (pendingVadSamples.isNotEmpty()) {
      // The detector keeps a partial window. The flush adds it to an open segment; without one the
      // engine wrapper scores it in a zero-padded window (positions clamped to the real input).
      config.runtime.acceptWaveform(pendingVadSamples)
      pendingVadSamples = FloatArray(0)
    }
    config.runtime.flush()
    appendDetectedSegments()
    emitEvent("pipeline.flushed", emptyMap())
  }

  private fun processCommands() {
    while (true) {
      val cmd = pendingCommands.poll() ?: return
      queueDepth.decrementAndGet()
      when (cmd) {
        is PipelineCommand.Flush -> PipelineFailures.completeFlush(
          cmd.completion, VadErrorCodes.OUT_OF_MEMORY, "voice activity detection",
        ) {
          flushInternal()
        }
        is PipelineCommand.Reset -> PipelineFailures.completeReset(
          cmd.completion, VadErrorCodes.OUT_OF_MEMORY, "voice activity detection",
        ) {
          config.runtime.reset()
          speech = false
          pendingVadSamples = FloatArray(0)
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
    val f = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(f, VadErrorCodes.OUT_OF_MEMORY, errorCode, error)
        return f
      }
      queueDepth.incrementAndGet()
      pendingCommands.put(PipelineCommand.Flush(f))
    }
    lock.withLock { dataAvailable.signal() }
    return f
  }

  override fun reset(): CompletableFuture<Unit> {
    val f = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(f, VadErrorCodes.OUT_OF_MEMORY, errorCode, error)
        return f
      }
      queueDepth.incrementAndGet()
      pendingCommands.put(PipelineCommand.Reset(f))
    }
    lock.withLock { dataAvailable.signal() }
    return f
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

  override fun release() {
    stop()
  }

  fun isSpeechDetectedNow(): Boolean = speech
  fun queueDepthNow(): Int = queueDepth.get()
}
