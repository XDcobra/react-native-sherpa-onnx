package com.sherpaonnx.lifecycle

import java.util.concurrent.CountDownLatch
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/** Queued tasks of a shut-down executor settle through `onDropped`; a running one finishes. */
class SettlingSerialExecutorTest {

  @Test
  fun shutdownSettlesQueuedTasksOnceAndLetsTheRunningOneFinish() {
    val executor = SettlingSerialExecutor("settling-test")
    val started = CountDownLatch(1)
    val release = CountDownLatch(1)
    val ran = AtomicInteger()
    val dropped = AtomicInteger()
    val finished = CountDownLatch(1)

    executor.execute(
      {
        started.countDown()
        // shutdownNow interrupts the running task; it ignores that and runs to its end.
        try {
          release.await(5, TimeUnit.SECONDS)
        } catch (e: InterruptedException) {
          release.await(5, TimeUnit.SECONDS)
        }
        ran.incrementAndGet()
        finished.countDown()
      },
      { dropped.addAndGet(100) },
    )
    assertTrue(started.await(5, TimeUnit.SECONDS))
    repeat(3) {
      executor.execute({ ran.addAndGet(1000) }, { dropped.incrementAndGet() })
    }

    executor.shutdown()
    // The three queued tasks settled, the running one did not.
    assertEquals(3, dropped.get())

    release.countDown()
    assertTrue(finished.await(5, TimeUnit.SECONDS))
    assertEquals(1, ran.get())
    // Nothing settles twice.
    executor.shutdown()
    assertEquals(3, dropped.get())
  }

  @Test
  fun executeAfterShutdownThrowsWithoutSettlingTwice() {
    val executor = SettlingSerialExecutor("settling-test-after")
    executor.shutdown()
    val dropped = AtomicInteger()
    try {
      executor.execute({ fail("must not run") }, { dropped.incrementAndGet() })
      fail("expected RejectedExecutionException")
    } catch (e: RejectedExecutionException) {
      // The caller settles a rejected execute itself; onDropped is for tasks that were queued.
    }
    assertEquals(0, dropped.get())
  }
}
