package com.sherpaonnx.lifecycle

import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class InstanceQueuesTest {

  @Test
  fun destroyDuringABlockedRun_resolvesAtOnce() {
    val runner = InstanceSerialRunner("test-queues")
    val queues = InstanceQueues(runner)
    val runStarted = CountDownLatch(1)
    val releaseRun = CountDownLatch(1)
    val destroyed = CountDownLatch(1)
    queues.run("separation:a") {
      runStarted.countDown()
      releaseRun.await(10, TimeUnit.SECONDS)
    }
    assertTrue(runStarted.await(5, TimeUnit.SECONDS))
    queues.lifecycle("separation:a") { destroyed.countDown() }
    // The run is still blocked, the destroy has already run.
    assertTrue(destroyed.await(2, TimeUnit.SECONDS))
    releaseRun.countDown()
    runner.shutdown()
  }

  @Test
  fun destroyAfterAQueuedInit_runsAfterIt() {
    val runner = InstanceSerialRunner("test-queues")
    val queues = InstanceQueues(runner)
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(2)
    queues.lifecycle("enhancement:a") { Thread.sleep(200); order.add("init"); done.countDown() }
    queues.lifecycle("enhancement:a") { order.add("destroy"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("init", "destroy"), order.toList())
    runner.shutdown()
  }

  @Test
  fun runsOfOneInstance_stayInCallOrder() {
    val runner = InstanceSerialRunner("test-queues")
    val queues = InstanceQueues(runner)
    val order = Collections.synchronizedList(mutableListOf<String>())
    val done = CountDownLatch(2)
    queues.run("tts:a") { Thread.sleep(150); order.add("first"); done.countDown() }
    queues.run("tts:a") { order.add("second"); done.countDown() }
    assertTrue(done.await(5, TimeUnit.SECONDS))
    assertEquals(listOf("first", "second"), order.toList())
    runner.shutdown()
  }

  @Test
  fun initDuringARun_doesNotWaitForIt() {
    val runner = InstanceSerialRunner("test-queues")
    val queues = InstanceQueues(runner)
    val runStarted = CountDownLatch(1)
    val releaseRun = CountDownLatch(1)
    val inited = CountDownLatch(1)
    queues.run("punctuation:a") {
      runStarted.countDown()
      releaseRun.await(10, TimeUnit.SECONDS)
    }
    assertTrue(runStarted.await(5, TimeUnit.SECONDS))
    queues.lifecycle("punctuation:a") { inited.countDown() }
    assertTrue(inited.await(2, TimeUnit.SECONDS))
    releaseRun.countDown()
    runner.shutdown()
  }
}
