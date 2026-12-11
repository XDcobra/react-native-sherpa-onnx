package com.sherpaonnx.livePipeline

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/** A worker's look at its input after an empty read: end, wait, or fail with the gone code. */
class LiveInputGoneTest {
  private class ScriptedInput(private val atEnd: Int) : LiveAudioInput {
    override val bufferId = "live_in"
    override fun drainInto(out: FloatArray, offset: Int, maxSamples: Int) = 0
    override fun cursorAtEnd() = atEnd
    override fun inputState() = atEnd
    override fun samplesSlice(startFrame: Int, frameCount: Int) = FloatArray(0)
    override fun close() = Unit
  }

  @Test
  fun finishedAndReadToItsEndEndsThePipeline() {
    assertTrue(ScriptedInput(1).cursorDone())
  }

  @Test
  fun aRecordingInputIsWaitedFor() {
    assertFalse(ScriptedInput(0).cursorDone())
  }

  @Test
  fun aReleasedOrMovedAudioInputFailsWithTheInvalidatedCode() {
    try {
      ScriptedInput(-1).cursorDone()
      fail("expected the gone failure")
    } catch (e: PipelineFailureException) {
      assertEquals("AUDIO_BUFFER_INVALIDATED", e.code)
      assertTrue(e.fatal)
      assertEquals(
        "Input live audio buffer live_in was released or moved while the pipeline ran",
        e.message,
      )
    }
  }

  @Test
  fun textAndSegmentInputsFailWithTheirNotFoundCodes() {
    assertEquals("TEXT_BUFFER_NOT_FOUND", LiveInputGone.text("txt_live_x").code)
    assertEquals(
      "Input live text buffer txt_live_x was released while the pipeline ran",
      LiveInputGone.text("txt_live_x").message,
    )
    assertEquals("SEGMENT_BUFFER_NOT_FOUND", LiveInputGone.segment("seg_live_x").code)
    assertEquals(
      "Input live segment buffer seg_live_x was released while the pipeline ran",
      LiveInputGone.segment("seg_live_x").message,
    )
  }

  @Test
  fun classifyKeepsTheGoneCode() {
    val gone = LiveInputGone.audio("live_in")
    val classified = PipelineFailures.classify(gone, "X_OUT_OF_MEMORY", "X_FAILED", "probe")
    assertEquals("AUDIO_BUFFER_INVALIDATED", classified.code)
    assertTrue(classified.fatal)
  }
}
