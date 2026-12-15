package com.sherpaonnx.lifecycle

import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class InstanceSerialRunnerTest {

  @Test
  fun run_doesNotBlockTheCaller() {
    val runner = InstanceSerialRunner("test-runner")
    val started = CountDownLatch(1)
    val release = CountDownLatch(1)
    val callerThread = Thread.currentThread()
    val blockThread = AtomicReference<Thread>()
    runner.run("a") {
      blockThread.set(Thread.currentThread())
      started.countDown()
      release.await(5, TimeUnit.SECONDS)
    }
    // run() returned while the block is still held open.
    assertTrue(started.await(5, TimeUnit.SECONDS))
    assertTrue(blockThread.get() !== callerThread)
    release.countDown()
    runner.shutdown()
  }

  @Test
  fun sameKey_runsInSubmissionOrderEvenWhenFirstIsSlow() {
    val runner = InstanceSerialRunner("test-runner")
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(3)
    runner.run("inst") { Thread.sleep(150); order.add("init"); done.countDown() }
    runner.run("inst") { order.add("unload"); done.countDown() }
    runner.run("inst") { order.add("init2"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("init", "unload", "init2"), order.toList())
    runner.shutdown()
  }

  @Test
  fun differentKeys_runInParallel() {
    val runner = InstanceSerialRunner("test-runner")
    val firstHeld = CountDownLatch(1)
    val secondRan = CountDownLatch(1)
    runner.run("a") { firstHeld.await(5, TimeUnit.SECONDS) }
    runner.run("b") { secondRan.countDown() }
    assertTrue(secondRan.await(5, TimeUnit.SECONDS))
    firstHeld.countDown()
    runner.shutdown()
  }

  @Test
  fun failingBlock_doesNotStallTheChain() {
    val seen = AtomicReference<Throwable>()
    val runner = InstanceSerialRunner("test-runner") { seen.set(it) }
    val next = CountDownLatch(1)
    runner.run("a") { throw IllegalStateException("boom") }
    runner.run("a") { next.countDown() }
    assertTrue(next.await(5, TimeUnit.SECONDS))
    assertEquals("boom", seen.get().message)
    runner.shutdown()
  }

  @Test
  fun afterShutdown_runRefusesTheBlock() {
    val runner = InstanceSerialRunner("test-runner")
    runner.shutdown()
    var ran = false
    assertFalse(runner.run("a") { ran = true })
    assertFalse(ran)
  }

  @Test
  fun shutdownNow_refusesNewBlocksAndInterruptsARunningOne() {
    val runner = InstanceSerialRunner("test-runner")
    val started = CountDownLatch(1)
    val interrupted = CountDownLatch(1)
    runner.run("a") {
      started.countDown()
      try {
        Thread.sleep(10_000)
      } catch (_: InterruptedException) {
        interrupted.countDown()
      }
    }
    assertTrue(started.await(5, TimeUnit.SECONDS))
    runner.shutdownNow()
    assertTrue(interrupted.await(5, TimeUnit.SECONDS))
    assertFalse(runner.run("b") {})
  }

  @Test
  fun differentKeys_runInParallelWhileOneIsLongRunning() {
    val runner = InstanceSerialRunner("test-runner")
    val longStarted = CountDownLatch(1)
    val releaseLong = CountDownLatch(1)
    val otherRan = CountDownLatch(1)
    runner.run("instance-a") {
      longStarted.countDown()
      releaseLong.await(10, TimeUnit.SECONDS)
    }
    assertTrue(longStarted.await(5, TimeUnit.SECONDS))
    // A second instance (an inference or a destroy) is not held up by the long run.
    runner.run("instance-b") { otherRan.countDown() }
    assertTrue(otherRan.await(5, TimeUnit.SECONDS))
    releaseLong.countDown()
    runner.shutdown()
  }

  @Test
  fun destroy_doesNotWaitForARunQueuedBeforeIt() {
    val runner = InstanceSerialRunner("test-runner")
    val runHeld = CountDownLatch(1)
    val runStarted = CountDownLatch(1)
    val destroyed = CountDownLatch(1)
    runner.run("inst") { runStarted.countDown(); runHeld.await(5, TimeUnit.SECONDS) }
    assertTrue(runStarted.await(5, TimeUnit.SECONDS))
    runner.runDestroy("inst") { destroyed.countDown() }
    // The destroy ran while the run still holds its slot.
    assertTrue(destroyed.await(2, TimeUnit.SECONDS))
    runHeld.countDown()
    runner.shutdown()
  }

  @Test
  fun destroy_waitsForAnInitBeforeIt() {
    val runner = InstanceSerialRunner("test-runner")
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(2)
    runner.runInit("inst") { Thread.sleep(150); order.add("init"); done.countDown() }
    runner.runDestroy("inst") { order.add("destroy"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("init", "destroy"), order.toList())
    runner.shutdown()
  }

  @Test
  fun aRunAndAnInitAfterADestroyWaitForIt() {
    val runner = InstanceSerialRunner("test-runner")
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(3)
    runner.runInit("inst") { Thread.sleep(150); order.add("init"); done.countDown() }
    runner.runDestroy("inst") { order.add("destroy"); done.countDown() }
    runner.run("inst") { order.add("run"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("init", "destroy", "run"), order.toList())
    runner.shutdown()
  }

  @Test
  fun anInitAfterARunWaitsForTheRun() {
    val runner = InstanceSerialRunner("test-runner")
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(2)
    runner.run("inst") { Thread.sleep(150); order.add("run"); done.countDown() }
    runner.runInit("inst") { order.add("init"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("run", "init"), order.toList())
    runner.shutdown()
  }
}
