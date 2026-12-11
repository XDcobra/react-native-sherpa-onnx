package com.sherpaonnx.livePipeline

import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class OfflineLivePipelineWorkerStopFlagTest {
  private class Probe : OfflineLivePipelineWorker(
    pipelineId = "probe",
    attachedSegmentationEngineId = "",
    audioInput = null,
    textInput = null,
  ) {
    override val outOfMemoryCode = "X_OUT_OF_MEMORY"
    override val failureCode = "X_FAILED"
    override val featureName = "probe"

    val stopRequested: Boolean get() = isStopRequested

    override fun onSegmentCommitted(segment: CommittedSegmentRef) = Unit

    fun outputWasFinalized() = endOnOutputFinalized()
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
    worker.outputWasFinalized()
    assertTrue(worker.stopRequested)
    val status = worker.getStatus()
    assertTrue(status.outputFinalized)
    assertNull(status.error)
    assertNull(status.errorCode)
  }
}
