package com.sherpaonnx.vad.pipeline

import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.lifecycle.ActivePipelineStop
import com.sherpaonnx.livePipeline.LiveAudioInput
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.vad.core.VadInstanceConfig
import com.sherpaonnx.vad.core.VadRuntime
import com.sherpaonnx.vad.core.VadRuntimeOptions
import com.sherpaonnx.vad.core.VadSegment
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * A stop of a worker whose thread is still inside an engine call: the worker counts as running
 * until the thread really ended, so the replace wait does not hand the engine to a new pipeline
 * while the old thread still uses it (the start is refused with `VAD_PIPELINE_ALREADY_RUNNING`).
 */
class VadPipelineWorkerStopTest {
  @After
  fun tearDown() {
    StreamingPipelineRegistry.clear()
    StreamingPipelineRegistry.resetCompletionPosterForTests()
  }

  private class EndlessInput : LiveAudioInput {
    override val bufferId = "live_vad_stop_in"

    override fun drainInto(out: FloatArray, offset: Int, maxSamples: Int): Int {
      out.fill(0.1f, offset, offset + maxSamples)
      return maxSamples
    }

    override fun cursorAtEnd(): Int = 0

    override fun inputState(): Int = 0

    override fun samplesSlice(startFrame: Int, frameCount: Int) = FloatArray(0)

    override fun close() = Unit
  }

  /** An engine call that does not return (and ignores interrupts) until [release]. */
  private class StuckRuntime : VadRuntime {
    val entered = CountDownLatch(1)
    private val released = AtomicBoolean(false)

    fun release() = released.set(true)

    override fun acceptWaveform(chunk: FloatArray) {
      entered.countDown()
      while (!released.get()) {
        try {
          Thread.sleep(5)
        } catch (_: InterruptedException) {
        }
      }
    }

    override fun flush() = Unit
    override fun reset() = Unit
    override fun isSpeechDetected() = false
    override fun popSegments(): List<VadSegment> = emptyList()
    override fun close() = Unit
  }

  @Test
  fun aWorkerStuckInTheEngineKeepsTheEngineUntilItsThreadEnded() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val runtime = StuckRuntime()
    val config = VadInstanceConfig(
      instanceId = "vad_stop_test_${System.nanoTime()}",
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
      inputEntry = LiveEntry("live_vad_stop_in", 16000),
      input = EndlessInput(),
      outputEntry = LiveSegmentEntry("seg_live_vad_stop_out"),
      config = config,
      chunkSize = 512,
      emitEvent = { _, _ -> },
    )
    val pipelineId = StreamingPipelineRegistry.registerAndStart(worker)
    val active = ConcurrentHashMap<String, String>()
    active[config.instanceId] = pipelineId
    assertTrue(runtime.entered.await(5, TimeUnit.SECONDS))

    // stop() gives up waiting for the thread after its own bound; the thread still runs.
    assertFalse(ActivePipelineStop.stopForReplace(config.instanceId, active, timeoutMs = 200))
    assertTrue("the thread is still inside the engine", worker.isRunning)
    assertEquals(pipelineId, active[config.instanceId])
    assertTrue(StreamingPipelineRegistry.get(pipelineId) != null)

    runtime.release()
    assertTrue(ActivePipelineStop.stopForReplace(config.instanceId, active, timeoutMs = 5_000))
    assertFalse(worker.isRunning)
    assertFalse(active.containsKey(config.instanceId))
  }
}
