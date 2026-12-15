package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.diarization.core.DiarizationErrorCodes
import com.sherpaonnx.diarization.pipeline.DiarizationStreamingPipelineWorker
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class PipelineWorkerOomTest {
  private fun rejected(future: CompletableFuture<Unit>, code: String) {
    val thrown = assertThrows(ExecutionException::class.java) { future.get(5, TimeUnit.SECONDS) }
    val failure = thrown.cause as PipelineFailureException
    assertEquals(code, failure.code)
    assertTrue(failure.fatal)
  }

  private fun assertStopped(worker: StreamingPipelineWorker, code: String) {
    val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
    while (worker.isRunning && System.nanoTime() < deadline) Thread.sleep(1)
    assertFalse(worker.isRunning)
    assertEquals(code, worker.getStatus().errorCode)
    rejected(worker.flush(), code)
    rejected(worker.reset(), code)
  }

  @Test
  fun offlineLiveFlushRunsTheTailAndRejectsQueuedCommandsOnOom() {
    for (oom in listOf(NativeOutOfMemoryException(" "), OutOfMemoryError())) {
      val firstSegment = CountDownLatch(1)
      val proceed = CountDownLatch(1)
      var detached = false
      val worker = object : OfflineLivePipelineWorker(
        pipelineId = "offline",
        attachedSegmentationEngineId = "engine",
        audioInput = null,
        textInput = null,
        detachEngine = { _, flushFinal -> detached = flushFinal },
        logFlush = {},
      ) {
        override val outOfMemoryCode = "X_OUT_OF_MEMORY"
        override val failureCode = "X_FAILED"
        override val featureName = "probe"
        override fun liveOutputs() = LiveOutputs(0, emptyList())
        private var index = 0

        override fun drainNextSegment(): DrainedSegment? {
          if (index == 2) return null
          val segment = CommittedSegmentRef.Text("x", "id", index++, 0, 1, "probe", null)
          return DrainedSegment(segment, 1)
        }

        override fun onSegmentCommitted(segment: CommittedSegmentRef) {
          if (detached) throw oom
          // Hold the first run until flush and the following reset have both been queued.
          firstSegment.countDown()
          check(proceed.await(5, TimeUnit.SECONDS))
        }
      }
      worker.start()
      try {
        assertTrue(firstSegment.await(5, TimeUnit.SECONDS))
        val flush = worker.flush()
        val reset = worker.reset()
        proceed.countDown()
        rejected(flush, "X_OUT_OF_MEMORY")
        rejected(reset, "X_OUT_OF_MEMORY")
        assertStopped(worker, "X_OUT_OF_MEMORY")
        assertEquals(1L, worker.getStatus().chunksProcessed)
        assertEquals("Not enough memory for probe", worker.getStatus().error)
      } finally {
        proceed.countDown()
        worker.stop()
      }
    }
  }

  private class IdleAudio : LiveAudioInput {
    override val bufferId = "audio"
    override fun drainInto(out: FloatArray, offset: Int, maxSamples: Int) = 0
    override fun cursorAtEnd() = 0
    override fun inputState() = 0
    override fun samplesSlice(startFrame: Int, frameCount: Int) = error("Unexpected audio read")
    override fun close() = Unit
  }

  @Test
  fun streamingFlushAndResetRejectInFlightAndQueuedCommandsAndReportOnce() {
    val code = DiarizationErrorCodes.DIARIZATION_OUT_OF_MEMORY
    val failures = listOf(
      NativeOutOfMemoryException(" "),
      OutOfMemoryError(),
      IllegalStateException("decoder: std::bad_alloc"),
      NativeCodedException(code, "allocation failed"),
    )
    for (resetFirst in listOf(false, true)) {
      for (cause in failures) {
        val entered = CountDownLatch(1)
        val proceed = CountDownLatch(1)
        val reports = AtomicInteger()
        fun fail(): Nothing {
          entered.countDown()
          check(proceed.await(5, TimeUnit.SECONDS))
          throw cause
        }
        var initialized = false
        val worker = DiarizationStreamingPipelineWorker(
          instanceId = "engine",
          inputEntry = LiveEntry("audio", 16000),
          input = IdleAudio(),
          outputEntry = LiveSegmentEntry("segments"),
          chunkSize = 16,
          feedNative = { error("Unexpected feed") },
          flushNative = { fail() },
          resetNative = {
            // start() resets synchronously before it launches the worker.
            if (initialized) fail()
            initialized = true
          },
          emitEvent = { type, _ -> if (type == "pipeline.error") reports.incrementAndGet() },
        )
        worker.start()
        try {
          val active = if (resetFirst) worker.reset() else worker.flush()
          assertTrue(entered.await(5, TimeUnit.SECONDS))
          val queued = if (resetFirst) worker.flush() else worker.reset()
          proceed.countDown()
          rejected(active, code)
          rejected(queued, code)
          assertStopped(worker, code)
          assertEquals(1, reports.get())
          if (cause.message.isNullOrBlank()) {
            assertEquals("Not enough memory for diarization", worker.getStatus().error)
          }
        } finally {
          proceed.countDown()
          worker.release()
        }
      }
    }
  }
}
