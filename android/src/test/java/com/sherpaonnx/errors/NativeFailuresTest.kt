package com.sherpaonnx.errors

import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.livePipeline.PipelineFailures
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class NativeFailuresTest {
  @Test
  fun allocationFailureTextMatchesWhatOrtAndLibcxxEmit() {
    assertTrue(NativeFailures.isAllocationFailureText("std::bad_alloc"))
    assertTrue(NativeFailures.isAllocationFailureText("Op failed: STD::BAD_ALLOC"))
    assertTrue(NativeFailures.isAllocationFailureText("bad allocation"))
    assertTrue(NativeFailures.isAllocationFailureText("Failed to allocate memory for requested buffer of size 12"))
    // An accelerator's device-memory error is a provider failure, not process memory.
    assertFalse(NativeFailures.isAllocationFailureText("CUDA Out Of Memory"))
  }

  @Test
  fun allocationFailureTextIgnoresOtherOrtMessages() {
    assertFalse(NativeFailures.isAllocationFailureText(null))
    assertFalse(NativeFailures.isAllocationFailureText(""))
    assertFalse(NativeFailures.isAllocationFailureText("GetStaticOutputShape: different ranks"))
    assertFalse(NativeFailures.isAllocationFailureText("Non-zero status code returned while running Conv node"))
    assertFalse(NativeFailures.isAllocationFailureText("Load model from /m/model.onnx failed:Protobuf parsing failed."))
    assertFalse(NativeFailures.isAllocationFailureText("Failed to load the model"))
  }

  @Test
  fun pipelineFailuresUsesTheSharedDetector() {
    val oom = RuntimeException("Run failed: Failed to allocate memory for requested buffer of size 9")
    assertTrue(PipelineFailures.isOutOfMemory(oom, "STT_OUT_OF_MEMORY"))
    assertTrue(PipelineFailures.isOutOfMemory(RuntimeException("x", NativeOutOfMemoryException("y")), "STT_OUT_OF_MEMORY"))
    // A coded failure with the module's out-of-memory code; the same text uncoded is not read.
    assertTrue(PipelineFailures.isOutOfMemory(NativeCodedException("STT_OUT_OF_MEMORY", "no"), "STT_OUT_OF_MEMORY"))
    assertFalse(PipelineFailures.isOutOfMemory(RuntimeException("STT_OUT_OF_MEMORY: no"), "STT_OUT_OF_MEMORY"))
    assertFalse(PipelineFailures.isOutOfMemory(RuntimeException("different ranks"), "STT_OUT_OF_MEMORY"))
  }

  @Test
  fun classifyKeepsAPipelineFailureAndMapsOutOfMemory() {
    val kept = PipelineFailureException(code = "X", message = "m")
    assertEquals(kept, PipelineFailures.classify(kept, "OOM", "FAILED", "feature"))
    val mapped = PipelineFailures.classify(RuntimeException("std::bad_alloc"), "OOM", "FAILED", "feature")
    assertEquals("OOM", mapped.code)
    assertTrue(mapped.fatal)
    val plain = PipelineFailures.classify(RuntimeException("boom"), "OOM", "FAILED", "feature")
    assertEquals("FAILED", plain.code)
    assertFalse(plain.fatal)
  }

  @Test
  fun resultMapFlagIsRead() {
    assertTrue(NativeFailures.isOutOfMemory(mapOf("outOfMemory" to true)))
    assertFalse(NativeFailures.isOutOfMemory(mapOf("outOfMemory" to false)))
    assertFalse(NativeFailures.isOutOfMemory(null))
  }

  @Test
  fun initMessageDiffersFromTheRunMessage() {
    val init = OfflineOomError.initMessage("speech-to-text", "std::bad_alloc")
    assertTrue(init.contains("load the speech-to-text model"))
    assertTrue(init.contains("std::bad_alloc"))
    assertFalse(init.contains("streaming mode"))
    assertTrue(OfflineOomError.message("speech-to-text").contains("streaming mode"))
  }
}
