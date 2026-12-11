package com.sherpaonnx.enhancement.pipeline

import com.sherpaonnx.audio.pipeline.LiveAppendOrigin
import com.sherpaonnx.audio.pipeline.LiveAudioPipelineWriter
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.enhancement.core.EnhancementErrorCodes
import com.sherpaonnx.enhancement.facade.SherpaOnnxEnhancementHelper
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.livePipeline.PipelineFailures
import com.sherpaonnx.livePipeline.cursorDone
import java.util.UUID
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

class EnhancementPipelineWorker internal constructor(
  private val instanceId: String,
  private val inputEntry: LiveEntry,
  /**
   * The input's pin and cursor from the start (`LiveStart`): every read goes through it, and the
   * worker's thread closes it once it ran.
   */
  private val input: LiveAudioInput,
  private val outputEntry: LiveEntry,
) : StreamingPipelineWorker {

  override val pipelineId: String = UUID.randomUUID().toString()

  private val gateKey = "online-enhancement:$instanceId"

  @Volatile
  override var isRunning: Boolean = false
    private set

  /**
   * The loop runs while this is set; [stop] and an end from inside the loop clear it. [isRunning]
   * stays true until the worker thread really ended (its finally block), so the registry, the
   * busy check and the replace wait never see a thread that still uses the engine as ended.
   */
  @Volatile private var loopActive = false

  private val executor = Executors.newSingleThreadExecutor { runnable ->
    Thread(runnable, "enhancement-pipeline-$pipelineId").apply { isDaemon = true }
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
  @Volatile private var errorBuffer: PipelineErrorBuffer? = null

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  @Volatile private var outputFinalized = false

  /** The audio output, looked at after a refused write (released: fail; finalized: end normally). */
  private val outputs = LiveOutputs(StartCodesId.Enhancement, listOf(LiveOutput(LiveBufKind.LIVE_AUDIO, outputEntry.bufferId)))

  /**
   * Ends the pipeline after an append into the output answered BUFFER_FINALIZED: a released (or
   * moved) output fails it with the module's code, a finalized one ends it normally.
   */
  private fun endOnRefusedOutput() {
    val refusal = outputs.look()
    if (refusal is OutputRefusal.Gone) {
      error = refusal.failure.message
      errorCode = refusal.failure.code
      errorBuffer = refusal.failure.errorBuffer
    } else {
      // Finalized (or a refusal that found the output still recording: as before, a normal end).
      outputFinalized = true
    }
    loopActive = false
  }

  private val lock = ReentrantLock()
  private val dataAvailable = lock.newCondition()
  private var appendListener: ((LiveFramesAppendedEvent) -> Unit)? = null

  private val commandQueue = LinkedBlockingQueue<PipelineCommand>()
  private val cmdLock = Any()

  private sealed class PipelineCommand {
    class Flush(val completion: CompletableFuture<Unit>) : PipelineCommand()
    class Reset(val completion: CompletableFuture<Unit>) : PipelineCommand()
  }

  override fun start() {
    isRunning = true
    loopActive = true

    appendListener = {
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

  private fun runLoop() {
    val chunkSize = SherpaOnnxEnhancementHelper.frameShift(instanceId)
    val sampleRate = SherpaOnnxEnhancementHelper.sampleRate(instanceId)
    val drainScratch = FloatArray(chunkSize.coerceAtLeast(1))
    try {
      while (loopActive) {
        processCommands()

        val n = input.drainInto(drainScratch, 0, chunkSize)
        if (n <= 0) {
          // Finished and read to its end: end normally; released or moved first: fail.
          if (input.cursorDone()) {
            if (NativeInstanceGate.beginUse(gateKey)) {
              try {
                val flushed = SherpaOnnxEnhancementHelper.flushOnline(instanceId)
                if (flushed.samples.isNotEmpty()) {
                  when (
                    outputEntry.tryAppendSamples(
                      flushed.samples,
                      sampleRate,
                      LiveAppendOrigin.Pipeline(LiveAudioPipelineWriter.ENHANCEMENT),
                    )
                  ) {
                    LiveEntry.AppendResult.APPENDED -> {
                      unitsWritten += flushed.samples.size
                    }
                    LiveEntry.AppendResult.BUFFER_FINALIZED -> {
                      endOnRefusedOutput()
                      break
                    }
                  }
                }
              } finally {
                NativeInstanceGate.endUse(gateKey)
              }
            }
            break
          }
          lock.withLock {
            dataAvailable.await(10, TimeUnit.MILLISECONDS)
          }
          continue
        }
        val chunk = if (n == drainScratch.size) drainScratch else drainScratch.copyOf(n)

        if (!NativeInstanceGate.beginUse(gateKey)) {
          loopActive = false
          break
        }
        val denoised = try {
          SherpaOnnxEnhancementHelper.runOnline(instanceId, chunk, sampleRate)
        } finally {
          NativeInstanceGate.endUse(gateKey)
        }
        if (denoised.samples.isNotEmpty()) {
          when (
            outputEntry.tryAppendSamples(
              denoised.samples,
              sampleRate,
              LiveAppendOrigin.Pipeline(LiveAudioPipelineWriter.ENHANCEMENT),
            )
          ) {
            LiveEntry.AppendResult.APPENDED -> {
              unitsWritten += denoised.samples.size
            }
            LiveEntry.AppendResult.BUFFER_FINALIZED -> {
              endOnRefusedOutput()
              break
            }
          }
        }

        unitsRead += chunk.size
        chunksProcessed++
      }
    } catch (e: Throwable) {
      // No Error may end the worker thread unreported: the status carries the failure.
      // A refused write: a finalized output ends the pipeline normally, a released one fails it.
      val refusal = outputs.refusal(e)
      if (refusal is OutputRefusal.Finalized) {
        outputFinalized = true
      } else {
        val failure = (refusal as? OutputRefusal.Gone)?.failure
          ?: PipelineFailures.classify(e, EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY, EnhancementErrorCodes.ENHANCEMENT_FAILED, "speech enhancement")
        error = failure.message
        errorCode = failure.code
        errorBuffer = failure.errorBuffer
      }
    } finally {
      input.close()
      appendListener?.let { inputEntry.removeAppendListener(it) }
      appendListener = null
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

  private fun processCommands() {
    while (true) {
      val cmd = commandQueue.poll() ?: return
      when (cmd) {
        is PipelineCommand.Flush -> {
          try {
            if (!NativeInstanceGate.beginUse(gateKey)) {
              cmd.completion.completeExceptionally(
                IllegalStateException("Online enhancement instance released"),
              )
              continue
            }
            try {
              val flushed = SherpaOnnxEnhancementHelper.flushOnline(instanceId)
              if (flushed.samples.isNotEmpty()) {
                when (
                  outputEntry.tryAppendSamples(
                    flushed.samples,
                    SherpaOnnxEnhancementHelper.sampleRate(instanceId),
                    LiveAppendOrigin.Pipeline(LiveAudioPipelineWriter.ENHANCEMENT),
                  )
                ) {
                  LiveEntry.AppendResult.APPENDED -> {
                    unitsWritten += flushed.samples.size
                  }
                  LiveEntry.AppendResult.BUFFER_FINALIZED -> endOnRefusedOutput()
                }
              }
              cmd.completion.complete(Unit)
            } finally {
              NativeInstanceGate.endUse(gateKey)
            }
          } catch (e: Throwable) {
            cmd.completion.completeExceptionally(e)
          }
        }

        is PipelineCommand.Reset -> {
          try {
            if (!NativeInstanceGate.beginUse(gateKey)) {
              cmd.completion.completeExceptionally(
                IllegalStateException("Online enhancement instance released"),
              )
              continue
            }
            try {
              SherpaOnnxEnhancementHelper.resetOnline(instanceId)
              cmd.completion.complete(Unit)
            } finally {
              NativeInstanceGate.endUse(gateKey)
            }
          } catch (e: Throwable) {
            cmd.completion.completeExceptionally(e)
          }
        }
      }
    }
  }

  override fun stop() {
    // Always join. Early `!isRunning` return raced unload/release against the
    // worker finally block (isRunning cleared before teardown completes).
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
