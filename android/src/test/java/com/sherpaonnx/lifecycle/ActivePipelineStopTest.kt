package com.sherpaonnx.lifecycle

import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The wait of a start that replaces a running pipeline: it ends, or the start must not run next to it. */
class ActivePipelineStopTest {
  @After
  fun tearDown() {
    StreamingPipelineRegistry.clear()
    StreamingPipelineRegistry.resetCompletionPosterForTests()
  }

  private class Probe(
    override val pipelineId: String,
    private val stopsOnRequest: Boolean,
  ) : StreamingPipelineWorker {
    private val running = AtomicBoolean(true)
    override val isRunning: Boolean get() = running.get()

    override fun start() {}

    override fun stop() {
      if (stopsOnRequest) running.set(false)
    }

    /** Ends a worker that ignores [stop], so the registry's watcher of it ends too. */
    fun end() = running.set(false)

    override fun flush(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun reset(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun getStatus() = StreamingPipelineStatus(running.get(), 0, 0, 0)

    override fun release() {}
  }

  @Test
  fun nothingTrackedCountsAsStopped() {
    val active = ConcurrentHashMap<String, String>()
    assertTrue(ActivePipelineStop.stopForReplace("i1", active, timeoutMs = 50))
  }

  @Test
  fun aPipelineThatStillRunsAfterTheWaitStaysTrackedAndTheReplaceFails() {
    val worker = Probe("pipe_stuck", stopsOnRequest = false)
    StreamingPipelineRegistry.registerAndStart(worker)
    val active = ConcurrentHashMap<String, String>()
    active["i1"] = "pipe_stuck"

    assertFalse(ActivePipelineStop.stopForReplace("i1", active, timeoutMs = 100))
    assertEquals("pipe_stuck", active["i1"])
    assertTrue(worker.isRunning)
    worker.end()
  }
}
