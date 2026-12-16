package com.sherpaonnx.kws.pipeline

import android.util.Log
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.kws.core.KwsErrorCodes
import com.sherpaonnx.kws.facade.SherpaOnnxKwsHelper
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.livePipeline.PipelineCommand
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.cursorDone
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

/**
 * Native streaming worker for Keyword Spotting (shared C API via JNI).
 *
 * After each decode, getResult → on hit commit + reset(stream) before further
 * decode (getResult is one-shot per hit).
 */
class KwsStreamingPipelineWorker internal constructor(
  override val pipelineId: String,
  private val instanceId: String,
  private val streamId: String,
  private val inputEntry: LiveEntry,
  /**
   * The input's pin and cursor from the start (`LiveStart`): every read goes through it, and the
   * worker's thread closes it once it ran.
   */
  private val input: LiveAudioInput,
  private val outputEntry: LiveTextEntry,
  private val sampleRate: Int,
  /** Samples per drain, already resolved by the native (sherpa-onnx-kws-init-defaults.h). */
  private val chunkSize: Int,
) : StreamingPipelineWorker {

  companion object {
    private const val LOG_TAG = "SherpaOnnxKws"
    private const val PREFIX = "[SherpaOnnx:kws]"
    private const val SOURCE = "kws_stream"
    /** Match sherpa-onnx python KWS examples: trailing silence before inputFinished. */
    private const val TAIL_PADDING_SECONDS = 0.66f
  }

  private val drainScratch = FloatArray(chunkSize)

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
    Thread(r, "kws-pipeline-$pipelineId").apply { isDaemon = true }
  }

  @Volatile
  private var chunksProcessed = 0L
  @Volatile
  private var unitsRead = 0L
  @Volatile
  private var unitsWritten = 0L
  @Volatile
  private var error: String? = null
  @Volatile
  private var errorCode: String? = null
  @Volatile
  private var errorBuffer: PipelineErrorBuffer? = null

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  @Volatile private var outputFinalized = false

  /** The text output, looked at after a refused write (released: fail; finalized: end normally). */
  private val outputs = LiveOutputs(StartCodesId.Kws, listOf(LiveOutput(LiveBufKind.LIVE_TEXT, outputEntry.bufferId)))
  private var hitCount = 0
  private var decodeStepsTotal = 0L
  private var emptyGetResults = 0L

  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private var appendListener: ((LiveFramesAppendedEvent) -> Unit)? = null

  private val commandQueue = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()

  override fun start() {
    isRunning = true
    loopActive = true

    appendListener = { _ ->
      lock.withLock { dataAvailable.signal() }
    }
    inputEntry.addAppendListener(appendListener!!)

    Log.i(LOG_TAG, "$PREFIX worker start pipelineId=$pipelineId chunkSize=$chunkSize")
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
    Log.e(LOG_TAG, "$PREFIX worker error pipelineId=$pipelineId: $error", failure)
  }

  private fun runLoop() {
    try {
      while (loopActive) {
        processCommands()

        val n = input.drainInto(drainScratch, 0, chunkSize)
        if (n <= 0) {
          // Finished and read to its end: end normally; released or moved first: fail.
          if (input.cursorDone()) {
            Log.i(
              LOG_TAG,
              "$PREFIX eof pipelineId=$pipelineId hitsSoFar=$hitCount " +
                "chunks=$chunksProcessed unitsRead=$unitsRead → autoFlush",
            )
            autoFlushAndCommit(endOfAudio = true)
            break
          }
          lock.withLock {
            dataAvailable.await(10, TimeUnit.MILLISECONDS)
          }
          continue
        }
        val chunk = if (n == drainScratch.size) drainScratch else drainScratch.copyOf(n)

        SherpaOnnxKwsHelper.nativeAcceptWaveform(instanceId, streamId, sampleRate, chunk)
        unitsRead += n

        var decodeSteps = 0
        var commitsThisChunk = 0
        while (SherpaOnnxKwsHelper.nativeIsReady(instanceId, streamId)) {
          SherpaOnnxKwsHelper.nativeDecode(instanceId, streamId)
          decodeSteps++
          decodeStepsTotal++
          val result = readResult()
          val kw = result.keyword
          if (kw.isNotEmpty()) {
            Log.i(
              LOG_TAG,
              "$PREFIX decodeHit pipelineId=$pipelineId chunk=$chunksProcessed " +
                "decodeStep=$decodeSteps keyword=$kw " +
                "tokens=${result.tokens.size} " +
                "ts0Us=${result.timestampsUs.firstOrNull()} startUs=${result.startUs}",
            )
            val before = hitCount
            maybeCommitHit(result)
            if (hitCount > before) {
              commitsThisChunk++
            }
          } else {
            emptyGetResults++
          }
        }
        chunksProcessed++

        if (commitsThisChunk > 0) {
          Log.d(
            LOG_TAG,
            "$PREFIX chunkDone pipelineId=$pipelineId chunk=$chunksProcessed " +
              "samples=${chunk.size} decodeSteps=$decodeSteps " +
              "commitsThisChunk=$commitsThisChunk hitsTotal=$hitCount",
          )
        }
      }
    } catch (e: NativeOutOfMemoryException) {
      recordFailure(PipelineFailures.outOfMemory(KwsErrorCodes.OUT_OF_MEMORY, e, "keyword spotting"))
    } catch (e: OutOfMemoryError) {
      recordFailure(PipelineFailures.outOfMemory(KwsErrorCodes.OUT_OF_MEMORY, e, "keyword spotting"))
    } catch (e: Throwable) {
      // No Error may end the worker thread unreported: the status carries the failure.
      // A refused write: a finalized output ends the pipeline normally, a released one fails it.
      val refusal = outputs.refusal(e)
      if (e is NativeCodedException && e.code == KwsErrorCodes.INSTANCE_NOT_FOUND) {
        // The engine was destroyed or re-initialized under this worker (the registry closed the id
        // before the stop reaches it): the pipeline ends as stopped, no error.
        StreamingPipelineRegistry.noteStopped(pipelineId)
      } else if (refusal is OutputRefusal.Finalized) {
        outputFinalized = true
      } else {
        val failure = (refusal as? OutputRefusal.Gone)?.failure
          ?: PipelineFailures.classify(e, KwsErrorCodes.OUT_OF_MEMORY, KwsErrorCodes.INTERNAL_ERROR, "keyword spotting")
        recordFailure(failure)
      }
    } finally {
      finishCleanup()
    }
  }

  private data class HitResult(
    val keyword: String,
    val tokens: Array<String>,
    /** Token start times and the keyword start in µs. */
    val timestampsUs: LongArray,
    val startUs: Long,
  )

  private fun readResult(): HitResult {
    val raw = SherpaOnnxKwsHelper.nativeGetResult(instanceId, streamId)
    val keyword = (raw?.get("keyword") as? String)?.trim().orEmpty()
    @Suppress("UNCHECKED_CAST")
    val tokenList = raw?.get("tokens") as? ArrayList<*>
    val tokens = tokenList
      ?.map { it?.toString().orEmpty() }
      ?.toTypedArray()
      ?: emptyArray()
    // so::Value boxes each 64-bit timestamp as Integer or Long, depending on its range.
    val times = raw?.get("timestampsUs") as? List<*> ?: emptyList<Number>()
    val tsArr = LongArray(times.size) { (times[it] as Number).toLong() }
    val startUs = (raw?.get("startUs") as? Number)?.toLong() ?: 0L
    return HitResult(keyword, tokens, tsArr, startUs)
  }

  private fun maybeCommitHit(result: HitResult) {
    val keyword = result.keyword
    if (keyword.isEmpty()) {
      return
    }

    hitCount++
    val createdAtMs = System.currentTimeMillis()
    val tokens = result.tokens
    val timestampsUs = result.timestampsUs
    val segmentMeta = mapOf<String, Any>(
      "__segmentReason" to "endpoint",
      "__segmentSource" to SOURCE,
      "__segmentCreatedAtMs" to createdAtMs.toDouble(),
      "source" to SOURCE,
      "keyword" to keyword,
      "startUs" to result.startUs.toDouble(),
    )
    val segmentIndex = outputEntry.commitSegment(
      text = keyword,
      tokens = tokens,
      timestampsUs = timestampsUs,
      source = SOURCE,
      meta = segmentMeta,
    )
    unitsWritten += keyword.length
    Log.i(
      LOG_TAG,
      "$PREFIX hit pipelineId=$pipelineId keyword=$keyword segmentIndex=$segmentIndex " +
        "hitCount=$hitCount tokens=${tokens.size} ts0Us=${timestampsUs.firstOrNull()} " +
        "startUs=${result.startUs} → reset(stream)",
    )
    SherpaOnnxKwsHelper.nativeResetStream(instanceId, streamId)
  }

  private fun appendTailPaddingIfNeeded(endOfAudio: Boolean) {
    if (!endOfAudio) {
      return
    }
    val padSamples = (sampleRate * TAIL_PADDING_SECONDS).toInt().coerceAtLeast(1)
    val tail = FloatArray(padSamples)
    SherpaOnnxKwsHelper.nativeAcceptWaveform(instanceId, streamId, sampleRate, tail)
    unitsRead += padSamples
    Log.i(
      LOG_TAG,
      "$PREFIX tailPad pipelineId=$pipelineId samples=$padSamples sr=$sampleRate",
    )
  }

  private fun autoFlushAndCommit(endOfAudio: Boolean) {
    appendTailPaddingIfNeeded(endOfAudio)
    if (endOfAudio) {
      SherpaOnnxKwsHelper.nativeInputFinished(instanceId, streamId)
    }
    var decodeSteps = 0
    var commits = 0
    while (SherpaOnnxKwsHelper.nativeIsReady(instanceId, streamId)) {
      SherpaOnnxKwsHelper.nativeDecode(instanceId, streamId)
      decodeSteps++
      decodeStepsTotal++
      val result = readResult()
      if (result.keyword.isNotEmpty()) {
        Log.i(
          LOG_TAG,
          "$PREFIX flushHit pipelineId=$pipelineId endOfAudio=$endOfAudio " +
            "decodeStep=$decodeSteps keyword=${result.keyword}",
        )
        val before = hitCount
        maybeCommitHit(result)
        if (hitCount > before) {
          commits++
        }
      } else {
        emptyGetResults++
      }
    }
    Log.i(
      LOG_TAG,
      "$PREFIX flushDone pipelineId=$pipelineId endOfAudio=$endOfAudio " +
        "decodeSteps=$decodeSteps commits=$commits hitsTotal=$hitCount",
    )
  }

  private fun processCommands() {
    while (true) {
      val cmd = commandQueue.poll() ?: return
      when (cmd) {
        is PipelineCommand.Flush -> PipelineFailures.completeFlush(
          cmd.completion, KwsErrorCodes.OUT_OF_MEMORY, "keyword spotting",
        ) {
          autoFlushAndCommit(endOfAudio = false)
        }
        is PipelineCommand.Reset -> PipelineFailures.completeReset(
          cmd.completion, KwsErrorCodes.OUT_OF_MEMORY, "keyword spotting",
        ) {
          SherpaOnnxKwsHelper.nativeResetStream(instanceId, streamId)
        }
      }
    }
  }

  private fun finishCleanup() {
    input.close()
    appendListener?.let { inputEntry.removeAppendListener(it) }
    appendListener = null
    try {
      SherpaOnnxKwsHelper.nativeReleaseStream(instanceId, streamId)
    } catch (e: Exception) {
      Log.w(LOG_TAG, "$PREFIX stream release failed pipelineId=$pipelineId: ${e.message}")
    }
    synchronized(cmdLock) {
      while (true) {
        val cmd = commandQueue.poll() ?: break
        PipelineFailures.finishFlush(cmd.completion, KwsErrorCodes.OUT_OF_MEMORY, errorCode, error)
      }
      loopActive = false
      isRunning = false
    }
    val audioSec =
      if (sampleRate > 0) unitsRead.toDouble() / sampleRate.toDouble() else 0.0
    Log.i(
      LOG_TAG,
      "$PREFIX sessionSummary pipelineId=$pipelineId hits=$hitCount " +
        "chunks=$chunksProcessed unitsRead=$unitsRead audioSec=${"%.2f".format(audioSec)} " +
        "decodeSteps=$decodeStepsTotal emptyGetResults=$emptyGetResults " +
        "unitsWritten=$unitsWritten " +
        "verdict=${
          when {
            unitsRead <= 0L -> "no_audio"
            decodeStepsTotal <= 0L -> "no_decode"
            hitCount <= 0 -> "model_no_match"
            else -> "ok_hits"
          }
        }",
    )
    executor.shutdown()
  }

  override fun stop() {
    // Always awaitTermination: isRunning=false in finally can race stream.release
    // with spotter unload during unload if stop() returns early.
    loopActive = false
    lock.withLock { dataAvailable.signal() }
    if (!executor.isShutdown) {
      executor.shutdown()
    }
    if (!executor.isTerminated) {
      if (!executor.awaitTermination(5, TimeUnit.SECONDS)) {
        Log.w(LOG_TAG, "$PREFIX stop await timeout pipelineId=$pipelineId → shutdownNow")
        executor.shutdownNow()
        executor.awaitTermination(2, TimeUnit.SECONDS)
      }
    }
  }

  override fun flush(): CompletableFuture<Unit> {
    val future = CompletableFuture<Unit>()
    synchronized(cmdLock) {
      if (!isRunning || !loopActive) {
        PipelineFailures.finishFlush(future, KwsErrorCodes.OUT_OF_MEMORY, errorCode, error)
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
        PipelineFailures.finishFlush(future, KwsErrorCodes.OUT_OF_MEMORY, errorCode, error)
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
