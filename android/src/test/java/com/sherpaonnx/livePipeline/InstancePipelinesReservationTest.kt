package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineStatus
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import org.junit.After
import org.junit.Before
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The start-versus-quiesce rule (common/SoStartReservations.h): a start reserves before it leases,
 * commits after its worker is registered, and a quiesce (stopActive) revokes the reservations
 * first, so no pipeline survives a quiesce that began after its start did.
 */
class InstancePipelinesReservationTest {
  @Before
  fun runCompletionsInline() {
    // The completion of a pipeline drops its registry entry; no main looper in a JVM test.
    StreamingPipelineRegistry.completionPoster = { block -> block() }
  }

  @After
  fun tearDown() {
    StreamingPipelineRegistry.clear()
    StreamingPipelineRegistry.resetCompletionPosterForTests()
  }

  private class Probe(override val pipelineId: String) : StreamingPipelineWorker {
    private val running = AtomicBoolean(true)
    override val isRunning: Boolean get() = running.get()

    override fun start() {}

    override fun stop() = running.set(false)

    override fun flush(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun reset(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun getStatus() = StreamingPipelineStatus(running.get(), 0, 0, 0)

    override fun release() {}
  }

  private fun register(pipelines: InstancePipelines, instanceId: String, pipelineId: String): Probe {
    val worker = Probe(pipelineId)
    pipelines.registerAndStart(worker) { pipelines.clear(instanceId, pipelineId) }
    return worker
  }

  @Test
  fun aCommitWithoutAQuiesceTracksThePipeline() {
    val pipelines = InstancePipelines()
    pipelines.reserve("i1").use { reservation ->
      val worker = register(pipelines, "i1", "p1")
      assertTrue(reservation.commit("p1"))
      assertTrue(pipelines.isRunning("i1"))
      assertTrue(pipelines.stopActive("i1", timeoutMs = 2_000))
      assertFalse(worker.isRunning)
    }
  }

  @Test
  fun aQuiesceAfterTheReservationRevokesTheCommit() {
    val pipelines = InstancePipelines()
    pipelines.reserve("i1").use { reservation ->
      // The quiesce ran before the worker was registered: it found nothing to stop.
      assertTrue(pipelines.stopActive("i1", timeoutMs = 2_000))
      val worker = register(pipelines, "i1", "p1")
      assertFalse(reservation.commit("p1"))
      // Not tracked (the commit failed): the caller stops its own worker.
      StreamingPipelineRegistry.stop("p1")
      assertFalse(worker.isRunning)
    }
    // Not tracked: a later quiesce has nothing to stop for it.
    assertTrue(pipelines.stopActive("i1", timeoutMs = 100))
  }

  @Test
  fun shutdownRevokesBothReservedAndStillQueuedStarts() {
    val old = InstancePipelines()
    val reserved = old.reserve("a")
    old.stopAll()
    val queued = old.reserve("b")
    for ((index, reservation) in listOf(reserved, queued).withIndex()) {
      val id = "late-$index"
      val worker = register(old, if (index == 0) "a" else "b", id)
      val committed = reservation.commit(id)
      if (!committed) StreamingPipelineRegistry.stop(id)
      assertFalse(committed)
      assertFalse(worker.isRunning)
    }
    val reload = InstancePipelines()
    old.stopAll()
    reload.reserve("c").use { reservation ->
      register(reload, "c", "fresh")
      assertTrue(reservation.commit("fresh"))
      assertTrue(reload.stopActive("c", timeoutMs = 2_000))
    }
  }

  @Test
  fun overlappingModulesStopOnlyTheirOwnWorkersIncludingLateStarts() {
    val tokenA = AtomicBoolean(false)
    val tokenB = AtomicBoolean(false)
    val a = InstancePipelines(tokenA)
    val b = InstancePipelines(tokenB)
    val late = a.reserve("same")
    val oldWorker = Probe("old")
    val newWorker = Probe("new")
    val oldStopped = CountDownLatch(1)
    val newStopped = CountDownLatch(1)

    // Another feature of A shuts down after B has been constructed.
    InstancePipelines(tokenA).stopAll()
    a.registerAndStart(oldWorker) { oldStopped.countDown() }
    assertFalse(late.commit(oldWorker.pipelineId))
    b.reserve("same").use { reservation ->
      b.registerAndStart(newWorker) { newStopped.countDown() }
      assertTrue(reservation.commit(newWorker.pipelineId))
    }
    assertTrue(oldStopped.await(2, TimeUnit.SECONDS))
    assertFalse(oldWorker.isRunning)
    a.stopAll()
    assertTrue(newWorker.isRunning)
    b.stopAll()
    assertTrue(newStopped.await(2, TimeUnit.SECONDS))
    assertFalse(newWorker.isRunning)
  }

  @Test
  fun shutdownStopsAWorkerThatOutlivedItsRegistryEntry() {
    val pipelines = InstancePipelines()
    val worker = Probe("removed")
    val completed = CountDownLatch(1)
    pipelines.registerAndStart(worker) { completed.countDown() }
    StreamingPipelineRegistry.remove(worker.pipelineId) // release() leaves this probe running
    assertTrue(worker.isRunning)
    try {
      pipelines.stopAll()
      assertTrue(completed.await(2, TimeUnit.SECONDS))
      assertFalse(worker.isRunning)
    } finally {
      worker.stop()
    }
  }

  @Test
  fun shutdownBetweenRegistrationAndWatcherStopsTheWorker() {
    val pipelines = InstancePipelines()
    val worker = Probe("starting")
    val completed = CountDownLatch(1)
    var reason: String? = null
    pipelines.registerAndStart(worker, onStarted = { pipelines.stopAll() }) {
      reason = it.reason
      completed.countDown()
    }
    assertTrue(completed.await(2, TimeUnit.SECONDS))
    assertEquals("stopped", reason)
    assertFalse(worker.isRunning)
  }

  @Test
  fun shutdownStopsAnAlreadyCommittedWorker() {
    val pipelines = InstancePipelines()
    val worker = Probe("tracked")
    val completed = CountDownLatch(1)
    pipelines.reserve("a").use { reservation ->
      pipelines.registerAndStart(worker) { completed.countDown() }
      assertTrue(reservation.commit(worker.pipelineId))
    }
    pipelines.stopAll()
    assertTrue(completed.await(2, TimeUnit.SECONDS))
    assertFalse(worker.isRunning)
  }

  @Test
  fun aReplaceDoesNotRevokeItsOwnReservation() {
    val pipelines = InstancePipelines()
    val old = register(pipelines, "i1", "old")
    pipelines.reserve("i1").use { reservation ->
      pipelines.track("i1", "old")
      assertTrue(pipelines.replaceActive("i1", timeoutMs = 2_000))
      assertFalse(old.isRunning)
      register(pipelines, "i1", "p2")
      assertTrue(reservation.commit("p2"))
    }
  }

  @Test
  fun aClosedReservationCannotCommit() {
    val pipelines = InstancePipelines()
    val reservation = pipelines.reserve("i1")
    reservation.close()
    assertFalse(reservation.commit("p1"))
  }

  @Test
  fun aQuiesceOfAnotherInstanceLeavesTheReservation() {
    val pipelines = InstancePipelines()
    pipelines.reserve("i1").use { reservation ->
      pipelines.stopActive("i2", timeoutMs = 100)
      register(pipelines, "i1", "p1")
      assertTrue(reservation.commit("p1"))
    }
  }

  /**
   * Threaded start against a destroy / re-init on fakes: the engine slot refuses a lease once it
   * is closing; the start follows the reserve -> lease -> register -> commit order. Whichever
   * interleaving happens, no worker runs once both have finished.
   */
  @Test
  fun aStartRacingAQuiesceNeverLeavesARunningPipeline() {
    repeat(150) { round ->
      val pipelines = InstancePipelines()
      val closing = AtomicBoolean(false)
      val go = CountDownLatch(1)
      var worker: Probe? = null
      val instanceId = "i$round"

      val start = Thread {
        go.await()
        pipelines.reserve(instanceId).use { reservation ->
          if (closing.get()) return@use // the slot refuses the lease: the start answers not found
          val w = register(pipelines, instanceId, "p$round")
          worker = w
          // Overtaken by the quiesce: the start stops its own worker, through the registry like the starts do.
          if (!reservation.commit("p$round")) StreamingPipelineRegistry.stop("p$round")
        }
      }
      val quiesce = Thread {
        go.await()
        closing.set(true)
        pipelines.stopActive(instanceId, timeoutMs = 2_000)
      }
      start.start()
      quiesce.start()
      go.countDown()
      start.join(5_000)
      quiesce.join(5_000)

      assertEquals("round $round: the worker must have ended", false, worker?.isRunning ?: false)
    }
  }
}
