package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.segment.pipeline.SegmentPipelineException
import com.sherpaonnx.text.pipeline.TextPipelineException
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
