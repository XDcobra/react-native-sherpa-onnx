package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.segment.pipeline.SegmentPipelineException
import com.sherpaonnx.text.pipeline.TextPipelineException
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CompletionException
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** How a failed pipeline run becomes a module error code: provider failure, out of memory, other. */
class PipelineFailuresTest {
  init {
    com.sherpaonnx.errors.FakeProviderReader.install()
  }

  @Test
  fun flushRejectsWithTheModuleCodeBeforeTheWorkerStops() {
    val failures = listOf(
      NativeOutOfMemoryException("native"),
      OutOfMemoryError("heap"),
      IllegalStateException("render failed: std::bad_alloc"),
      NativeCodedException("STT_OUT_OF_MEMORY", "coded"),
      IllegalStateException("wrapped", OutOfMemoryError("heap")),
    )
    for (cause in failures) {
      val future = CompletableFuture<Unit>()
      val thrown = assertThrows(cause.javaClass) {
        PipelineFailures.completeFlush(future, "STT_OUT_OF_MEMORY", "speech-to-text") { throw cause }
      }
      assertSame(cause, thrown)
      assertTrue(future.isCompletedExceptionally)
      val failure = assertThrows(CompletionException::class.java) { future.join() }.cause as PipelineFailureException
      assertSame(cause, failure.cause)
      assertEquals("STT_OUT_OF_MEMORY", failure.code)
      assertTrue(failure.fatal)
    }
  }

  @Test
  fun queuedFlushRetainsAnAllocationFailureAndOrdinaryStopsStillResolve() {
    val failed = CompletableFuture<Unit>()
    PipelineFailures.finishFlush(failed, "DIARIZATION_OUT_OF_MEMORY", "DIARIZATION_OUT_OF_MEMORY", "heap")
    assertTrue(failed.isCompletedExceptionally)
    val failure = assertThrows(CompletionException::class.java) { failed.join() }.cause as PipelineFailureException
    assertEquals("DIARIZATION_OUT_OF_MEMORY", failure.code)
    val stopped = CompletableFuture<Unit>()
    PipelineFailures.finishFlush(stopped, "DIARIZATION_OUT_OF_MEMORY", null, null)
    assertTrue(stopped.isDone)
    assertEquals(Unit, stopped.join())
    val unrelated = CompletableFuture<Unit>()
    PipelineFailures.finishFlush(unrelated, "DIARIZATION_OUT_OF_MEMORY", "STT_OUT_OF_MEMORY", "heap")
    assertEquals(Unit, unrelated.getNow(null))
  }

  @Test
  fun ordinaryResetFailuresSettleBeforeTheWorkerAppliesItsStopPolicy() {
    for (stopOnFailure in listOf(false, true)) {
      val future = CompletableFuture<Unit>()
      val cause = IllegalStateException("reset failed")
      fun reset() = PipelineFailures.completeReset(future, "STT_OUT_OF_MEMORY", "speech-to-text", stopOnFailure) {
        throw cause
      }
      if (stopOnFailure) {
        assertSame(cause, assertThrows(IllegalStateException::class.java) { reset() })
      } else {
        reset()
      }
      assertTrue(future.isCompletedExceptionally)
      assertSame(cause, assertThrows(CompletionException::class.java) { future.join() }.cause)
    }
  }

  @Test
  fun nonAllocationErrorsRejectTheCommandAndStopTheWorker() {
    val future = CompletableFuture<Unit>()
    val error = AssertionError("broken engine")
    assertSame(error, assertThrows(AssertionError::class.java) {
      PipelineFailures.completeFlush(future, "STT_OUT_OF_MEMORY", "speech-to-text") { throw error }
    })
    assertSame(error, assertThrows(CompletionException::class.java) { future.join() }.cause)
  }

  private fun classify(e: Throwable) =
    PipelineFailures.classify(e, "X_OUT_OF_MEMORY", "X_FAILED", "probe")

  @Test
  fun providerFailureStopsThePipelineWithItsCodeAndProvider() {
    val e = ProviderErrors.ProviderFailedException(
      "X_PROVIDER_FAILED",
      "Decode failed (execution provider xnnpack)",
      "xnnpack",
    )
    val failure = classify(e)
    assertEquals("X_PROVIDER_FAILED", failure.code)
    assertTrue(failure.fatal)
    assertTrue(failure.message!!.startsWith("X_PROVIDER_FAILED:"))
    assertEquals("xnnpack", ProviderErrors.providerOfMessage(failure.message))
  }

  @Test
  fun wrappedCodedProviderFailureIsStillClassified() {
    val native = NativeCodedException(
      "X_PROVIDER_FAILED",
      "X_PROVIDER_FAILED: Decode failed (execution provider coreml)",
    )
    val failure = classify(IllegalStateException("worker failed", native))
    assertEquals("X_PROVIDER_FAILED", failure.code)
    assertTrue(failure.fatal)
    assertEquals(native.message, failure.message)
    assertEquals("coreml", ProviderErrors.providerOfMessage(failure.message))
  }

  @Test
  fun anAcceleratorsDeviceMemoryErrorIsAProviderFailureNotOutOfMemory() {
    val e = NativeCodedException(
      "X_PROVIDER_FAILED",
      "Neural Engine: out of memory (execution provider coreml)",
    )
    val failure = classify(e)
    assertEquals("X_PROVIDER_FAILED", failure.code)
    assertTrue(failure.fatal)
  }

  @Test
  fun outOfMemoryTakesPriorityOverAProviderFailure() {
    val oom = NativeOutOfMemoryException("Decode failed: std::bad_alloc")
    val provider = IllegalStateException(
      "Decode failed (execution provider xnnpack)",
      oom,
    )
    val failure = classify(provider)
    assertEquals("X_OUT_OF_MEMORY", failure.code)
    assertTrue(failure.fatal)
  }

  @Test
  fun onlyAFailedWriteIntoALiveTextOrSegmentOutputCountsAsAnOutputWriteFailure() {
    assertTrue(PipelineFailures.isOutputWriteFailure(TextPipelineException("TEXT_INVALID_STATE", "commitSegment failed")))
    assertTrue(PipelineFailures.isOutputWriteFailure(SegmentPipelineException("SEGMENT_ALREADY_FINALIZED", "finalized")))
    assertFalse(PipelineFailures.isOutputWriteFailure(OutOfMemoryError("heap")))
    assertFalse(PipelineFailures.isOutputWriteFailure(RuntimeException("engine failed")))
  }

  @Test
  fun aCodedNativeFailureKeepsItsCode() {
    for (code in listOf(
      "LANGUAGE_ID_INSTANCE_NOT_FOUND",
      "TTS_BUFFER_NOT_FOUND",
      "AUDIO_BUFFER_SOURCE_MODIFIED",
    )) {
      val failure = classify(NativeCodedException(code, "native failure"))
      assertEquals(code, failure.code)
      assertEquals("native failure", failure.message)
      assertFalse(failure.fatal)
      assertNull(failure.errorBuffer)
    }
  }

  @Test
  fun aCodedFailureThatNamesABufferIsFatalAndKeepsTheBuffer() {
    val failure = classify(
      NativeCodedException("X_BUFFER_NOT_FOUND", "Output live text buffer t was released", "t", "output", "liveText"),
    )
    assertEquals("X_BUFFER_NOT_FOUND", failure.code)
    assertTrue(failure.fatal)
    assertEquals(PipelineErrorBuffer("t", "output", "liveText"), failure.errorBuffer)
  }

  @Test
  fun aCodedOutOfMemoryFailureKeepsTheModuleOutOfMemoryCode() {
    val failure = classify(NativeCodedException("X_OUT_OF_MEMORY", "no memory"))
    assertEquals("X_OUT_OF_MEMORY", failure.code)
    assertTrue(failure.fatal)
  }

  @Test
  fun completionNamesTheProviderOnlyForAProviderFailureCode() {
    assertEquals(
      "coreml",
      StreamingPipelineEvents.errorProviderOf("X_PROVIDER_FAILED", "X_PROVIDER_FAILED: boom (execution provider coreml)"),
    )
    assertEquals("unknown", StreamingPipelineEvents.errorProviderOf("X_PROVIDER_FAILED", "boom"))
    assertNull(StreamingPipelineEvents.errorProviderOf("X_FAILED", "boom (execution provider coreml)"))
    assertNull(StreamingPipelineEvents.errorProviderOf(null, "boom (execution provider coreml)"))
    // A bare suffix is not a module code.
    assertNull(StreamingPipelineEvents.errorProviderOf("_PROVIDER_FAILED", "boom (execution provider coreml)"))
  }
}
