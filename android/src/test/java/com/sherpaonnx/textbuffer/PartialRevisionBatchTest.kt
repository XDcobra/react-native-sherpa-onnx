package com.sherpaonnx.textbuffer

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PartialRevisionBatchTest {
  private fun partial(buffer: String, length: Int, revision: Long) =
    mapOf<String, Any?>("liveBufferId" to buffer, "utf16Length" to length, "revision" to revision)

  @Test
  fun nestedWriteArrivingBeforeTheOuterOneStaysTheDeliveredPartial() {
    val batch = PartialRevisionBatch()
    // The nested partial (newer revision) is dispatched first, the stale outer one after it.
    assertTrue(batch.offer("b", partial("b", 4, 6)))
    assertFalse(batch.offer("b", partial("b", 10, 5)))
    val delivered = batch.take("b")!!
    assertEquals(6L, delivered["revision"])
    assertEquals(4, delivered["utf16Length"])
  }

  @Test
  fun inOrderArrivalKeepsTheLatest() {
    val batch = PartialRevisionBatch()
    batch.offer("b", partial("b", 1, 1))
    batch.offer("b", partial("b", 2, 2))
    assertEquals(2L, batch.take("b")!!["revision"])
    assertNull(batch.take("b"))
  }

  @Test
  fun buffersAreIndependentAndDrainReturnsTheNewestOfEach() {
    val batch = PartialRevisionBatch()
    batch.offer("a", partial("a", 1, 3))
    batch.offer("a", partial("a", 1, 2))
    batch.offer("c", partial("c", 1, 1))
    val drained = batch.drain().associateBy { it["liveBufferId"] }
    assertEquals(3L, drained["a"]!!["revision"])
    assertEquals(1L, drained["c"]!!["revision"])
    assertTrue(batch.offer("a", partial("a", 1, 9)))
  }
}
