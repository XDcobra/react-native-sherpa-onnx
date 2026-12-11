package com.sherpaonnx.vad.pipeline

import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.vad.core.VadInstanceConfig
import com.sherpaonnx.vad.core.VadRuntime
import com.sherpaonnx.vad.core.VadRuntimeOptions
import com.sherpaonnx.vad.core.VadSegment
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The live VAD worker against an input that ends, keeps recording or goes away (released or
 * moved) while it runs: it ends normally, waits, or fails with `AUDIO_BUFFER_INVALIDATED` instead
 * of polling a gone buffer forever. Every way out lets go of the input's pin and cursor once.
 */
class VadPipelineWorkerInputTest {
  /** Hands out [chunks] chunks of samples, then answers [atEnd] (after [recordingRounds] zeros). */
  private class ScriptedInput(
    private var chunks: Int,
    private val recordingRounds: Int,
    private val atEnd: Int,
  ) : LiveAudioInput {
    override val bufferId = "live_vad_in"
    val closed = AtomicInteger(0)
    private var looks = 0

    override fun drainInto(out: FloatArray, offset: Int, maxSamples: Int): Int {
      if (chunks <= 0) return 0
      chunks--
      out.fill(0.1f, offset, offset + maxSamples)
      return maxSamples
    }

    override fun cursorAtEnd(): Int = if (looks++ < recordingRounds) 0 else atEnd

    override fun inputState(): Int = atEnd

    override fun samplesSlice(startFrame: Int, frameCount: Int) = FloatArray(0)

    override fun close() {
      closed.incrementAndGet()
    }
  }

  private class QuietRuntime : VadRuntime {
    var flushes = 0
    var accepted = 0

    override fun acceptWaveform(chunk: FloatArray) {
      accepted += chunk.size
    }

    override fun flush() {
      flushes++
    }

    override fun reset() = Unit
    override fun isSpeechDetected() = false
    override fun popSegments(): List<VadSegment> = emptyList()
    override fun close() = Unit
  }

  private class Run(val worker: VadPipelineWorker, val events: List<Pair<String, Map<String, Any?>>>)

  private fun run(input: ScriptedInput, runtime: QuietRuntime): Run {
    val events = CopyOnWriteArrayList<Pair<String, Map<String, Any?>>>()
    val config = VadInstanceConfig(
      instanceId = "vad_input_test_${System.nanoTime()}",
      modelType = "silero_vad",
      modelDir = "",
      sampleRate = 16000,
      provider = "cpu",
      numThreads = 1,
      debug = false,
      runtimeOptions = VadRuntimeOptions.Silero(
        scoreThreshold = 0.5,
        minSpeechDurationMs = 250,
        minSilenceDurationMs = 100,
        windowSize = 512,
        maxSpeechDurationMs = 20000,
      ),
      runtime = runtime,
    )
    val worker = VadPipelineWorker(
      instanceId = config.instanceId,
      inputEntry = LiveEntry("live_vad_in", 16000),
      input = input,
      outputEntry = LiveSegmentEntry("seg_live_vad_out"),
      config = config,
      chunkSize = 512,
      emitEvent = { type, payload -> events += type to payload },
    )
    worker.start()
    val deadline = System.currentTimeMillis() + 5_000
    while (worker.isRunning && System.currentTimeMillis() < deadline) Thread.sleep(5)
    return Run(worker, events)
  }

  @Test
  fun aReleasedInputEndsThePipelineWithTheInvalidatedCode() {
    val input = ScriptedInput(chunks = 2, recordingRounds = 3, atEnd = -1)
    val r = run(input, QuietRuntime())
    assertFalse("the worker must not wait for a gone input", r.worker.isRunning)
    val status = r.worker.getStatus()
    assertEquals("AUDIO_BUFFER_INVALIDATED", status.errorCode)
    assertTrue(status.error!!.contains("live_vad_in"))
    assertEquals(1, input.closed.get())
    val error = r.events.single { it.first == "pipeline.error" }
    assertEquals("AUDIO_BUFFER_INVALIDATED", error.second["errorCode"])
    assertTrue(r.events.none { it.first == "pipeline.completed" })
  }

  @Test
  fun aFinishedInputReadToItsEndCompletes() {
    val input = ScriptedInput(chunks = 2, recordingRounds = 2, atEnd = 1)
    val runtime = QuietRuntime()
    val r = run(input, runtime)
    assertFalse(r.worker.isRunning)
    val status = r.worker.getStatus()
    assertNull(status.error)
    assertNull(status.errorCode)
    assertEquals(1, runtime.flushes)
    assertEquals(1024, runtime.accepted)
    assertEquals(1, input.closed.get())
    assertTrue(r.events.any { it.first == "pipeline.completed" })
  }

  @Test
  fun aRecordingInputIsWaitedForUntilTheStop() {
    val input = ScriptedInput(chunks = 0, recordingRounds = Int.MAX_VALUE, atEnd = 0)
    val events = CopyOnWriteArrayList<String>()
    val runtime = QuietRuntime()
    val config = VadInstanceConfig(
      instanceId = "vad_input_wait_${System.nanoTime()}",
      modelType = "silero_vad",
      modelDir = "",
      sampleRate = 16000,
      provider = "cpu",
      numThreads = 1,
      debug = false,
      runtimeOptions = VadRuntimeOptions.Silero(0.5, 250, 100, 512, 20000),
      runtime = runtime,
    )
    val worker = VadPipelineWorker(
      instanceId = config.instanceId,
      inputEntry = LiveEntry("live_vad_in", 16000),
      input = input,
      outputEntry = LiveSegmentEntry("seg_live_vad_out"),
      config = config,
      chunkSize = 512,
      emitEvent = { type, _ -> events += type },
    )
    worker.start()
    Thread.sleep(100)
    assertTrue("a recording input keeps the worker waiting", worker.isRunning)
    worker.stop()
    assertFalse(worker.isRunning)
    assertNull(worker.getStatus().errorCode)
    assertEquals(1, input.closed.get())
  }
}
