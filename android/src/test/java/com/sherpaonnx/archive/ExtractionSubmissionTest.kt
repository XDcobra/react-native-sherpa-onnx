package com.sherpaonnx.archive

import com.sherpaonnx.archive.core.ExtractionSubmission
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The registration of an extraction is ended exactly once on a path that never reaches native code. */
class ExtractionSubmissionTest {
  @Test
  fun aRejectedTaskEndsTheRegistrationAndAnswersThePromise() {
    val executor = Executors.newSingleThreadExecutor()
    executor.shutdown()
    val ended = mutableListOf<String>()
    val rejections = mutableListOf<Throwable>()
    var ran = false

    val queued = ExtractionSubmission.submit(
      executor = executor,
      operationId = "op-1",
      endOperation = { ended += it },
      onRejected = { rejections += it },
      task = { ran = true },
    )

    assertFalse(queued)
    assertFalse(ran)
    assertEquals(listOf("op-1"), ended)
    assertEquals(1, rejections.size)
    assertTrue(rejections[0] is RejectedExecutionException)
  }

  @Test
  fun aQueuedTaskKeepsTheRegistrationForTheWorker() {
    val ended = mutableListOf<String>()
    var rejected = false
    var ran = false

    val queued = ExtractionSubmission.submit(
      executor = { it.run() },
      operationId = "op-2",
      endOperation = { ended += it },
      onRejected = { rejected = true },
      task = { ran = true },
    )

    assertTrue(queued)
    assertTrue(ran)
    assertFalse(rejected)
    assertTrue(ended.isEmpty())
  }
}
