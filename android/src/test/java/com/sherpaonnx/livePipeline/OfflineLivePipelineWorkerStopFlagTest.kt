package com.sherpaonnx.livePipeline

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class OfflineLivePipelineWorkerStopFlagTest {
  private class Probe(
    look: (Int, Int, String) -> Boolean = { _, _, _ -> true },
  ) : OfflineLivePipelineWorker(
    pipelineId = "probe",
    attachedSegmentationEngineId = "",
    audioInput = null,
    textInput = null,
  ) {
    private val outputs = LiveOutputs(0, listOf(LiveOutput(LiveBufKind.LIVE_TEXT, "txt_live_out")), look)
    override fun liveOutputs(): LiveOutputs = outputs

    override val outOfMemoryCode = "X_OUT_OF_MEMORY"
    override val failureCode = "X_FAILED"
    override val featureName = "probe"

    val stopRequested: Boolean get() = isStopRequested

    override fun onSegmentCommitted(segment: CommittedSegmentRef) = Unit

    fun outputWasRefused() = endOnRefusedOutput()

    override fun isEngineGone(e: Throwable) = e is com.sherpaonnx.errors.NativeCodedException && e.code == "X_INSTANCE_NOT_FOUND"

    fun goneFor(e: Throwable) = isEngineGone(e)
  }

  @Test
  fun stopFlagFlipsOnStop() {
    val worker = Probe()
    assertFalse(worker.stopRequested)
    worker.stop()
    assertTrue(worker.stopRequested)
  }

  @Test
  fun aFinalizedOutputEndsTheWorkerWithoutAnError() {
    val worker = Probe()
    assertFalse(worker.getStatus().outputFinalized)
    worker.outputWasRefused()
    assertTrue(worker.stopRequested)
    val status = worker.getStatus()
    assertTrue(status.outputFinalized)
    assertNull(status.error)
    assertNull(status.errorCode)
  }

  @Test
  fun aReleasedOutputFailsTheWorkerWithTheModuleCodeAndTheBuffer() {
    val worker = Probe { _, _, id ->
      throw com.sherpaonnx.errors.NativeCodedException(
        "STT_BUFFER_NOT_FOUND",
        "Output live text buffer $id was released while the pipeline ran",
        id,
        "output",
        "liveText",
      )
    }
    worker.outputWasRefused()
    assertTrue(worker.stopRequested)
    val status = worker.getStatus()
    assertFalse(status.outputFinalized)
    assertEquals("STT_BUFFER_NOT_FOUND", status.errorCode)
    assertEquals(
      com.sherpaonnx.audio.pipeline.PipelineErrorBuffer("txt_live_out", "output", "liveText"),
      status.errorBuffer,
    )
  }

  @Test
  fun onlyTheInstanceNotFoundCodeMeansTheEngineIsGone() {
    val worker = Probe()
    assertTrue(worker.goneFor(com.sherpaonnx.errors.NativeCodedException("X_INSTANCE_NOT_FOUND", "gone")))
    assertFalse(worker.goneFor(com.sherpaonnx.errors.NativeCodedException("X_INVALID_ARGUMENT", "bad")))
    assertFalse(worker.goneFor(IllegalStateException("X_INSTANCE_NOT_FOUND")))
  }
}
