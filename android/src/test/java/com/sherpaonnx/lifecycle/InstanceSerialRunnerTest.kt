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
}
