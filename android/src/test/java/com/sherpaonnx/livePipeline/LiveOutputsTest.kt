package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.text.pipeline.TextPipelineException
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/** A refused write into a pipeline's outputs: a released output fails, a finalized one ends normally. */
class LiveOutputsTest {
  private fun gone(id: String, kind: String) =
    NativeCodedException("X_BUFFER_NOT_FOUND", "Output live buffer $id was released", id, "output", kind)

  private val text = LiveOutput(LiveBufKind.LIVE_TEXT, "txt_live_a")
  private val seg = LiveOutput(LiveBufKind.LIVE_SEG, "seg_live_b")

  @Test
  fun aReleasedOutputIsGoneWithItsCodeAndBuffer() {
    val outputs = LiveOutputs(0, listOf(text, seg)) { _, _, id ->
      if (id == "seg_live_b") throw gone(id, "liveSegment") else false
    }
    val refusal = outputs.look()
    assertTrue(refusal is OutputRefusal.Gone)
    val failure = (refusal as OutputRefusal.Gone).failure
    assertEquals("X_BUFFER_NOT_FOUND", failure.code)
    assertTrue(failure.fatal)
    assertEquals(PipelineErrorBuffer("seg_live_b", "output", "liveSegment"), failure.errorBuffer)
  }

  @Test
  fun aGoneOutputWinsOverAFinalizedOne() {
    val outputs = LiveOutputs(0, listOf(text, seg)) { _, _, id ->
      if (id == "seg_live_b") throw gone(id, "liveSegment") else true
    }
    assertTrue(outputs.look() is OutputRefusal.Gone)
  }

  @Test
  fun aFinalizedOutputEndsNormally() {
    val outputs = LiveOutputs(0, listOf(text, seg)) { _, _, id -> id == "txt_live_a" }
    assertSame(OutputRefusal.Finalized, outputs.look())
  }

  @Test
  fun anOutputThatStillRecordsIsNoRefusal() {
    val outputs = LiveOutputs(0, listOf(text)) { _, _, _ -> false }
    assertSame(OutputRefusal.None, outputs.look())
  }

  @Test
  fun onlyARefusedWriteLooksAtTheOutputs() {
    var looked = false
    val outputs = LiveOutputs(0, listOf(text)) { _, _, _ ->
      looked = true
      true
    }
    assertSame(OutputRefusal.None, outputs.refusal(IllegalStateException("engine failed")))
    assertFalse(looked)
    assertSame(OutputRefusal.Finalized, outputs.refusal(TextPipelineException("TEXT_ALREADY_FINALIZED", "finalized")))
    assertTrue(looked)
  }

  @Test
  fun anEmptyIdIsNoOutputAndAFailureWithoutABufferIsIgnored() {
    val outputs = LiveOutputs(0, listOf(LiveOutput(LiveBufKind.LIVE_SEG, ""), text)) { _, _, id ->
      if (id.isEmpty()) fail("an empty id is never looked at")
      throw NativeCodedException("PIPELINE_FAILED", "Invalid start code table")
    }
    assertSame(OutputRefusal.None, outputs.look())
  }
}
