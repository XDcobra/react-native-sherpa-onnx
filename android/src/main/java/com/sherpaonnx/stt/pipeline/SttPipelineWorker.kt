package com.sherpaonnx.stt.pipeline

import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.livePipeline.cursorDone
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.facade.SherpaOnnxOnlineSttHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry
import com.sherpaonnx.text.pipeline.TextSegment
import java.util.concurrent.CompletableFuture
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs
import com.sherpaonnx.livePipeline.OutputRefusal

class SttPipelineWorker internal constructor(
  override val pipelineId: String,
  private val instanceId: String,
  private val streamId: String,
  private val sampleRate: Int,
  private val inputEntry: LiveEntry,
  /**
   * The input's pin and cursor from the start (`LiveStart`): every read goes through it, and the
   * worker's thread closes it once it ran.
   */
  private val input: LiveAudioInput,
  private val outputEntry: LiveTextEntry,
  private val chunkSize: Int,
  private val onSegmentCommitted: ((segment: TextSegment, totalSegments: Int) -> Unit)? = null,
) : StreamingPipelineWorker {

  companion object {
    private const val LOG_TAG = "SherpaOnnx:SttPipelineWorker"
  }

  /** First non-blank streaming hypothesis (for sessionEnd summary). */
  private var dbgFirstHypothesis: String? = null

  /** Commits from mid-stream endpoint detection (before EOF). */
  private var dbgEndpointCommits: Int = 0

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
    Thread(r, "stt-pipeline-$pipelineId").apply { isDaemon = true }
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
  private val outputs = LiveOutputs(StartCodesId.Stt, listOf(LiveOutput(LiveBufKind.LIVE_TEXT, outputEntry.bufferId)))
  private val drainScratch = FloatArray(chunkSize)

  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private var appendListener: ((LiveFramesAppendedEvent) -> Unit)? = null

  private val commandQueue = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()

  private sealed class PipelineCommand {
    class Flush(val completion: CompletableFuture<Unit>) : PipelineCommand()
    class Reset(val completion: CompletableFuture<Unit>) : PipelineCommand()
  }

  private data class StreamResult(
    val text: String,
    val tokens: Array<String>,
    val timestampsUs: LongArray,
    /** Segment start on the stream timeline in µs; null when the model reports none. */
    val startTimeUs: Long?,
  )

  private fun readResult(): StreamResult {
    @Suppress("UNCHECKED_CAST")
    val raw = SherpaOnnxOnlineSttHelper.nativeGetResult(instanceId, streamId)
    val text = raw?.get("text") as? String ?: ""
    val tokensList = raw?.get("tokens") as? ArrayList<*>
    val tokens = tokensList
      ?.mapNotNull { it as? String }
      ?.toTypedArray()
      ?: emptyArray()
    val timestampsUs = when (val ts = raw?.get("timestampsUs")) {
      is LongArray -> ts
      is ArrayList<*> -> {
        val out = LongArray(ts.size)
        for (i in ts.indices) {
          out[i] = (ts[i] as? Number)?.toLong() ?: 0L
        }
        out
      }
      else -> LongArray(0)
    }
    val startTimeUs = (raw?.get("startTimeUs") as? Number)?.toLong()
    return StreamResult(
      text = text,
      tokens = tokens,
      timestampsUs = timestampsUs,
      startTimeUs = startTimeUs,
    )
  }

  override fun start() {
    isRunning = true
    loopActive = true

    appendListener = { _ ->
      lock.withLock { dataAvailable.signal() }
    }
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

  private fun failOutOfMemory(detail: String?) {
    errorCode = SttErrorCodes.STT_OUT_OF_MEMORY
    error = detail?.takeIf { it.isNotBlank() } ?: "Not enough memory for speech-to-text"
  }

  private fun previewForLog(s: String, maxChars: Int = 96): String {
    val t = s.trim()
    if (t.length <= maxChars) return t
    return t.take(maxChars) + "…"
  }

  private fun runLoop() {
    try {
      while (loopActive) {
        processCommands()

        val n = input.drainInto(drainScratch, 0, chunkSize)
        if (n <= 0) {
          // Finished and read to its end: end normally; released or moved first: fail.
          if (input.cursorDone()) {
            autoFlushAndCommit(endOfAudio = true)
            break
          }
          lock.withLock {
            dataAvailable.await(10, TimeUnit.MILLISECONDS)
          }
          continue
        }
        val chunk = if (n == drainScratch.size) drainScratch else drainScratch.copyOf(n)

        SherpaOnnxOnlineSttHelper.nativeAcceptWaveform(
          instanceId, streamId, sampleRate, chunk
        )
        unitsRead += n

        while (SherpaOnnxOnlineSttHelper.nativeIsReady(instanceId, streamId)) {
          SherpaOnnxOnlineSttHelper.nativeDecode(instanceId, streamId)
        }
        chunksProcessed++

        val result = readResult()

        if (result.text.isNotBlank()) {
          if (dbgFirstHypothesis == null) dbgFirstHypothesis = result.text
        }

        if (result.text.isNotBlank()) {
          outputEntry.writePartial(result.text)
        }

        if (SherpaOnnxOnlineSttHelper.nativeIsEndpoint(instanceId, streamId)) {
          if (result.text.isNotBlank()) {
            dbgEndpointCommits++
            val createdAtMs = System.currentTimeMillis()
            val segmentMeta = mapOf<String, Any>(
              "__segmentReason" to "endpoint",
              "__segmentSource" to "segmentation_engine",
              "__segmentCreatedAtMs" to createdAtMs,
            )
            val segmentIndex = outputEntry.commitSegment(
              text = result.text,
              tokens = result.tokens,
              timestampsUs = result.timestampsUs,
              startTimeUs = result.startTimeUs,
              source = "stt_stream",
              meta = segmentMeta,
            )
            onSegmentCommitted?.invoke(
              TextSegment(
                text = result.text,
                tokens = result.tokens,
                timestampsUs = result.timestampsUs,
                startTimeUs = result.startTimeUs,
                source = "stt_stream",
                segmentIndex = segmentIndex,
                meta = segmentMeta,
              ),
              outputEntry.segmentCount,
            )
            unitsWritten += result.text.length
            outputEntry.writePartial("")
          }
          SherpaOnnxOnlineSttHelper.nativeResetStream(instanceId, streamId)
        }
      }
    } catch (e: NativeOutOfMemoryException) {
      failOutOfMemory(e.message)
    } catch (e: OutOfMemoryError) {
      failOutOfMemory(e.message)
    } catch (e: PipelineFailureException) {
      // A coded end (the input went away while the pipeline ran): its code as it is.
      errorCode = e.code
      error = e.message
      errorBuffer = e.errorBuffer
    } catch (e: Exception) {
      if (e is NativeCodedException && e.code == SttErrorCodes.INSTANCE_NOT_FOUND) {
        // The engine was destroyed or re-initialized under this worker (the registry closed the id
        // before the stop reaches it): the pipeline ends as stopped, no error.
        StreamingPipelineRegistry.noteStopped(pipelineId)
      } else when (val refusal = outputs.refusal(e)) {
        // A write into a finalized output: the pipeline ends normally.
        OutputRefusal.Finalized -> outputFinalized = true
        // A released output: the pipeline fails with STT_BUFFER_NOT_FOUND (the buffer in userInfo).
        is OutputRefusal.Gone -> {
          errorCode = refusal.failure.code
          error = refusal.failure.message
          errorBuffer = refusal.failure.errorBuffer
        }
        OutputRefusal.None -> if (PipelineFailures.isOutOfMemory(e, SttErrorCodes.STT_OUT_OF_MEMORY)) {
          // A native wrapper reported the allocation failure.
          failOutOfMemory(e.message)
        } else if (e is NativeCodedException && ProviderErrors.providerFailureOf(e) == null) {
          // A coded native failure keeps its code, as everywhere (PipelineFailures.classify).
          errorCode = e.code
          error = e.message
        } else {
          // A decode that failed off cpu arrives as `STT_PROVIDER_FAILED` from the native wrapper.
          val providerFailure = ProviderErrors.providerFailureOf(e)
          errorCode = providerFailure?.code ?: SttErrorCodes.TRANSCRIBE_FAILED
          error = ProviderErrors.completionError(e, "Unknown error in STT pipeline")
        }
      }
    } catch (e: Error) {
      // No Error may end the worker unreported.
      errorCode = SttErrorCodes.INTERNAL_ERROR
      error = e.message ?: "Unknown error in STT pipeline"
    } finally {
      input.close()
      appendListener?.let { inputEntry.removeAppendListener(it) }
      appendListener = null
      SherpaOnnxOnlineSttHelper.nativeReleaseStream(instanceId, streamId)
      synchronized(cmdLock) {
        while (true) {
          val cmd = commandQueue.poll() ?: break
          when (cmd) {
            is PipelineCommand.Flush -> cmd.completion.complete(Unit)
            is PipelineCommand.Reset -> cmd.completion.complete(Unit)
          }
        }
        loopActive = false
        isRunning = false
      }
      executor.shutdown()
    }
  }

  /**
   * Feeds the end-of-audio zero padding: max(0.8 s, (T + 2) frames), T = encoder chunk
   * size from the model metadata (0.8 s for families without one). InputFinished does not
   * pad, so a short input would never fill one encoder chunk and a longer one would lose
   * its last partial chunk. The padding is not counted in [unitsRead]. Returns its size.
   */
  private fun appendTailPaddingIfNeeded(): Int {
    val padSamples = SherpaOnnxOnlineSttHelper.nativeGetTailPadSamples(instanceId)
    if (padSamples <= 0) return 0
    SherpaOnnxOnlineSttHelper.nativeAcceptWaveform(
      instanceId, streamId, sampleRate, FloatArray(padSamples)
    )
    return padSamples
  }

  /**
   * Decode tail and optionally commit the final hypothesis.
   *
   * When [endOfAudio] is true (live input buffer finalized / file ingest done),
   * call InputFinished so sherpa-onnx can flush internal frames before the last
   * decode passes — omitting this often truncates the transcript.
   *
   * At end of audio, zeros are appended first (see [appendTailPaddingIfNeeded]). A
   * mid-stream flush ([endOfAudio] false) is never padded.
   */
  private fun autoFlushAndCommit(endOfAudio: Boolean = false) {
    val tailPadSamples = if (endOfAudio) appendTailPaddingIfNeeded() else 0
    if (endOfAudio) {
      SherpaOnnxOnlineSttHelper.nativeInputFinished(instanceId, streamId)
    }
    var tailDecodePasses = 0
    while (SherpaOnnxOnlineSttHelper.nativeIsReady(instanceId, streamId)) {
      SherpaOnnxOnlineSttHelper.nativeDecode(instanceId, streamId)
      tailDecodePasses++
    }
    val rawResult = readResult()
    // The padding is silence: a token timestamp past the real input end is clamped to it.
    val result =
      if (endOfAudio && sampleRate > 0) {
        // Token timestamps are relative to the segment start (startTimeUs on the session clock).
        val inputEndUs = unitsRead * 1_000_000L / sampleRate
        val limitUs = maxOf(0L, inputEndUs - maxOf(0L, rawResult.startTimeUs ?: 0L))
        rawResult.copy(timestampsUs = LongArray(rawResult.timestampsUs.size) {
          minOf(rawResult.timestampsUs[it], limitUs)
        })
      } else {
        rawResult
      }
    if (endOfAudio) {
      val firstLen = dbgFirstHypothesis?.length ?: 0
      val finalLen = result.text.length
      val ft = dbgFirstHypothesis?.trimStart().orEmpty()
      val rt = result.text.trimStart()
      val finalExtendsFirstOpening =
        ft.isNotEmpty() && rt.startsWith(ft) && rt.length >= ft.length
      Log.i(
        LOG_TAG,
        "sessionEnd {pipelineId=$pipelineId, unitsRead=$unitsRead, chunks=$chunksProcessed, " +
          "endpointCommits=$dbgEndpointCommits, tailPadSamples=$tailPadSamples, " +
          "tailDecodePasses=$tailDecodePasses, " +
          "firstHypLen=$firstLen, finalLen=$finalLen, finalExtendsFirst=$finalExtendsFirstOpening, " +
          "preview=\"${previewForLog(result.text, 80)}\"}",
      )
    }
    if (result.text.isNotBlank()) {
      val createdAtMs = System.currentTimeMillis()
      val segmentMeta = mapOf<String, Any>(
        "__segmentReason" to "endpoint",
        "__segmentSource" to "segmentation_engine",
        "__segmentCreatedAtMs" to createdAtMs,
      )
      val segmentIndex = outputEntry.commitSegment(
        text = result.text,
        tokens = result.tokens,
        timestampsUs = result.timestampsUs,
        startTimeUs = result.startTimeUs,
        source = "stt_stream",
        meta = segmentMeta,
      )
      onSegmentCommitted?.invoke(
        TextSegment(
          text = result.text,
          tokens = result.tokens,
          timestampsUs = result.timestampsUs,
          startTimeUs = result.startTimeUs,
          source = "stt_stream",
          segmentIndex = segmentIndex,
          meta = segmentMeta,
        ),
        outputEntry.segmentCount,
      )
      unitsWritten += result.text.length
      outputEntry.writePartial("")
    }
  }

  private fun processCommands() {
    while (true) {
      val cmd = commandQueue.poll() ?: return
      when (cmd) {
        is PipelineCommand.Flush -> {
          try {
            // Do not call InputFinished: more audio may still arrive.
            autoFlushAndCommit(endOfAudio = false)
            cmd.completion.complete(Unit)
          } catch (e: Exception) {
            cmd.completion.completeExceptionally(e)
          }
        }
        is PipelineCommand.Reset -> {
          try {
            SherpaOnnxOnlineSttHelper.nativeResetStream(instanceId, streamId)
            outputEntry.writePartial("")
            cmd.completion.complete(Unit)
          } catch (e: Exception) {
            cmd.completion.completeExceptionally(e)
          }
        }
      }
    }
  }

  override fun stop() {
    // Always join. Early `!isRunning` return raced unload/release against the
    // worker finally block (isRunning cleared before stream.release completes).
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
      if (!isRunning || !loopActive) {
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
    errorCode = errorCode,
    outputFinalized = outputFinalized,
    errorBuffer = errorBuffer,
  )

  override fun release() {
    stop()
  }
}
