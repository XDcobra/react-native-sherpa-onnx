package com.sherpaonnx.textbuffer

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PartialRevisionBatchTest {
  private fun partial(buffer: String, length: Int, revision: Long) =
    mapOf<String, Any?>("liveBufferId" to buffer, "utf16Length" to length, "revision" to revision)

  private fun installedBatch() = PartialRevisionBatch<String>().apply { context = "initial" }

  private fun PartialRevisionBatch<String>.offer(id: String, payload: Map<String, Any?>): Boolean =
    offer(id, payload) { true }

  private fun PartialRevisionBatch<String>.take(id: String): Map<String, Any?>? {
    var result: Map<String, Any?>? = null
    deliver(id) { _, payload -> result = payload }
    return result
  }

  @Test
  fun nestedWriteArrivingBeforeTheOuterOneStaysTheDeliveredPartial() {
    val batch = installedBatch()
    batch.register("b")
    // The nested partial (newer revision) is dispatched first, the stale outer one after it.
    assertTrue(batch.offer("b", partial("b", 4, 6)))
    assertFalse(batch.offer("b", partial("b", 10, 5)))
    val delivered = batch.take("b")!!
    assertEquals(6L, delivered["revision"])
    assertEquals(4, delivered["utf16Length"])
  }

  @Test
  fun inOrderArrivalKeepsTheLatest() {
    val batch = installedBatch()
    batch.register("b")
    batch.offer("b", partial("b", 1, 1))
    batch.offer("b", partial("b", 2, 2))
    assertEquals(2L, batch.take("b")!!["revision"])
    assertNull(batch.take("b"))
  }

  @Test
  fun buffersAreIndependentAndDrainReturnsTheNewestOfEach() {
    val batch = installedBatch()
    batch.register("a")
    batch.register("c")
    batch.offer("a", partial("a", 1, 3))
    batch.offer("a", partial("a", 1, 2))
    batch.offer("c", partial("c", 1, 1))
    val drained = mutableMapOf<String, Map<String, Any?>>()
    batch.drain { _, payload -> drained[payload["liveBufferId"] as String] = payload }
    assertEquals(3L, drained["a"]!!["revision"])
    assertEquals(1L, drained["c"]!!["revision"])
    assertTrue(batch.offer("a", partial("a", 1, 9)))
  }

  @Test
  fun lateOlderAndEqualRevisionsCannotStartAnotherBatch() {
    val batch = installedBatch()
    batch.register("b")
    assertTrue(batch.offer("b", partial("b", 2, 8)))
    assertFalse(batch.offer("b", partial("b", 99, 8)))
    assertEquals(2, batch.take("b")!!["utf16Length"])
    assertFalse(batch.offer("b", partial("b", 3, 7)))
    assertFalse(batch.offer("b", partial("b", 4, 8)))
    assertNull(batch.take("b"))
    assertTrue(batch.offer("b", partial("b", 1, 9)))
    batch.drain { _, payload -> assertEquals(9L, payload["revision"]) }
    assertFalse(batch.offer("b", partial("b", 5, 8)))
  }

  @Test
  fun syncDropsStaleAndDuplicateRevisionsAndSupersedesQueuedBatches() {
    val batch = installedBatch()
    batch.register("b")
    val revisions = mutableListOf<Long>()
    fun sync(revision: Long) {
      batch.deliver("b", partial("b", 1, revision)) { _, payload ->
        revisions.add(payload["revision"] as Long)
      }
    }
    sync(4)
    sync(3)
    sync(4)
    assertFalse(batch.offer("b", partial("b", 1, 2)))
    assertTrue(batch.offer("b", partial("b", 1, 6)))
    sync(5)
    sync(7)
    assertNull(batch.take("b"))
    assertEquals(listOf(4L, 7L), revisions)
  }

  @Test
  fun releaseDropsPendingAndDeliveredStateWithoutResurrection() {
    val batch = installedBatch()
    batch.register("b")
    batch.deliver("b", partial("b", 1, 8)) { _, _ -> }
    assertTrue(batch.offer("b", partial("b", 2, 9)))
    batch.forget("b")
    assertNull(batch.take("b"))
    assertFalse(batch.offer("b", partial("b", 3, 10)))
    batch.deliver("b", partial("b", 4, 11)) { _, _ -> error("released buffer") }
    batch.register("b")
    assertTrue(batch.offer("b", partial("b", 1, 1)))
    assertEquals(1L, batch.take("b")!!["revision"])
  }

  @Test
  fun bufferRegisteredBeforeInstallSurvivesContextChanges() {
    val batch = PartialRevisionBatch<String>()
    batch.register("b")
    batch.context = "first"
    val seen = mutableListOf<Pair<String, Long>>()
    val emit = { context: String, payload: Map<String, Any?> ->
      seen.add(context to (payload["revision"] as Long))
      Unit
    }

    batch.deliver("b", partial("b", 1, 4), emit)
    assertTrue(batch.offer("b", partial("b", 1, 5)))
    batch.context = "second"
    batch.deliver("b", emit = emit)

    assertTrue(batch.offer("b", partial("b", 1, 6)))
    batch.context = null
    batch.deliver("b", emit = emit)
    batch.context = "third"
    assertFalse(batch.offer("b", partial("b", 1, 5)))
    assertTrue(batch.offer("b", partial("b", 1, 7)))
    batch.deliver("b", emit = emit)

    batch.forget("b")
    assertFalse(batch.offer("b", partial("b", 1, 8)))
    batch.deliver("b", partial("b", 1, 8), emit)
    assertEquals(listOf("first" to 4L, "second" to 5L, "third" to 7L), seen)
  }

  @Test
  fun rejectedPostClearsPendingAndAllowsAnotherSchedule() {
    val batch = installedBatch()
    batch.register("b")
    batch.deliver("b", partial("b", 1, 1)) { _, _ -> }
    var attempts = 0
    assertFalse(batch.offer("b", partial("b", 1, 2)) {
      attempts++
      false
    })
    assertNull(batch.take("b"))
    assertFalse(batch.offer("b", partial("b", 1, 1)))
    assertTrue(batch.offer("b", partial("b", 1, 3)) {
      attempts++
      true
    })
    assertEquals(2, attempts)
    assertEquals(3L, batch.take("b")!!["revision"])
  }
}
