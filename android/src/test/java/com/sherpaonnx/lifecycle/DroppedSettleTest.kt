package com.sherpaonnx.lifecycle

import org.junit.Assert.assertEquals
import org.junit.Assert.fail
import org.junit.Test

/** A dropped queued run settles its promise exactly once, also when a cancel settled it before. */
class DroppedSettleTest {

  @Test
  fun rejectsWhenTheDropHandlerDidNotFindItSettled() {
    var rejects = 0
    settleDropped({ false }) { rejects++ }
    assertEquals(1, rejects)
  }

  @Test
  fun doesNotRejectAPromiseThatACancelAlreadySettled() {
    var rejects = 0
    settleDropped({ true }) { rejects++ }
    assertEquals(0, rejects)
  }

  @Test
  fun stillRejectsWhenTheDropHandlerThrows() {
    var rejects = 0
    try {
      settleDropped({ throw IllegalStateException("free failed") }) { rejects++ }
      fail("the handler's exception must propagate")
    } catch (e: IllegalStateException) {
      assertEquals("free failed", e.message)
    }
    assertEquals(1, rejects)
  }
}
