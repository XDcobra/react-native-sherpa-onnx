package com.sherpaonnx.audio.pipeline

import java.util.concurrent.CompletableFuture
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * Guards the HybridData crash class: completion must not run on ForkJoinPool.
 * Without Robolectric we inject [StreamingPipelineRegistry.completionPoster].
 */
class StreamingPipelineRegistryCompletionTest {

  @After
  fun tearDown() {
    // A watcher polls until its worker ended: end every worker a test left running, so no watcher
    // thread (nor anything else) outlives the test.
    startedRunningWorkers.forEach { it.stop() }
    startedRunningWorkers.clear()
    StreamingPipelineRegistry.clear()
    StreamingPipelineRegistry.resetCompletionPosterForTests()
  }

  @Test
  fun completionCallback_runsViaCompletionPoster_notOnPollThread() {
    val posterThreadName = "test-completion-poster"
    val callbackThread = CopyOnWriteArrayList<String>()
    val done = CountDownLatch(1)

    StreamingPipelineRegistry.completionPoster = { block ->
      Thread({
        block()
      }, posterThreadName).start()
    }

    val id = StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker("pipe_immediate"),
    ) { completion ->
      callbackThread.add(Thread.currentThread().name)
      assertEquals("completed", completion.reason)
      assertEquals("pipe_immediate", completion.pipelineId)
      done.countDown()
    }

    assertEquals("pipe_immediate", id)
    assertTrue("completion timed out", done.await(3, TimeUnit.SECONDS))
    assertEquals(listOf(posterThreadName), callbackThread.toList())
    // release happens on poster thread after callback
    awaitRemoved("pipe_immediate")
  }

  private val startedRunningWorkers = CopyOnWriteArrayList<StreamingPipelineWorker>()

  private fun watcherThreads(): List<Thread> =
    Thread.getAllStackTraces().keys.filter { it.name == "pipeline-completion-watcher" && it.isAlive }

  @Test
  fun aWatcherOfALongRunningPipelineParksBetweenPollsInsteadOfSpinning() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = RunningWorker("pipe_long_running")
    startedRunningWorkers += worker
    StreamingPipelineRegistry.registerAndStart(worker)
    Thread.sleep(300) // past the short first polls
    val watchers = watcherThreads()
    assertTrue("the running pipeline has a watcher", watchers.isNotEmpty())
    // A watcher that spins is runnable in (nearly) every sample; one that parks between polls is
    // waiting in all but the instants it wakes to look at its worker.
    var runnable = 0
    val samples = 300
    repeat(samples) {
      if (watchers.any { it.state == Thread.State.RUNNABLE }) runnable++
      Thread.sleep(5)
    }
    assertTrue("a watcher was runnable in $runnable of $samples samples", runnable < samples / 10)
    StreamingPipelineRegistry.stop(worker.pipelineId)
    awaitRemoved(worker.pipelineId)
  }

  @Test
  fun aStopWakesTheParkedWatcherAtOnceAndTheWatcherThreadEnds() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = RunningWorker("pipe_wake_on_stop")
    startedRunningWorkers += worker
    StreamingPipelineRegistry.registerAndStart(worker) { completion ->
      assertEquals("stopped", completion.reason)
      done.countDown()
    }
    Thread.sleep(1200) // the poll interval has grown to its cap
    val startedAt = System.nanoTime()
    StreamingPipelineRegistry.stop(worker.pipelineId)
    assertTrue("the completion waited for the next poll", done.await(2, TimeUnit.SECONDS))
    val tookMs = (System.nanoTime() - startedAt) / 1_000_000
    assertTrue("a stop took ${tookMs}ms to be seen", tookMs < 150)
    awaitRemoved(worker.pipelineId)
    // No watcher keeps running work: every one is idle in the pool or gone.
    assertTrue(watcherThreads().none { it.state == Thread.State.RUNNABLE })
  }

  @Test
  fun aPipelineCompletesWhileManyOthersRun_noWatcherWaitsForAFreeThread() {
    // More running pipelines than the common ForkJoinPool has threads: each watcher polls until its
    // worker ends, so a shared pool would leave the last watcher queued and its completion unsent.
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val running = (1..(Runtime.getRuntime().availableProcessors() * 4 + 8)).map {
      RunningWorker("pipe_running_$it")
    }
    startedRunningWorkers += running
    running.forEach { StreamingPipelineRegistry.registerAndStart(it) }
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.registerAndStart(RunningWorker("pipe_last")) { completion ->
      assertEquals("stopped", completion.reason)
      done.countDown()
    }
    StreamingPipelineRegistry.stop("pipe_last")
    assertTrue("a completion waited behind the running pipelines", done.await(3, TimeUnit.SECONDS))
    running.forEach { StreamingPipelineRegistry.stop(it.pipelineId) }
  }

  @Test
  fun controlCallsAfterCompletion_stopStatusAndFlushResolve_resetRejects() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    StreamingPipelineRegistry.registerAndStart(ImmediateFinishWorker("pipe_done")) { done.countDown() }
    assertTrue(done.await(3, TimeUnit.SECONDS))
    awaitRemoved("pipe_done")

    StreamingPipelineRegistry.stop("pipe_done")
    StreamingPipelineRegistry.stop("pipe_done")
    assertEquals(false, StreamingPipelineRegistry.getStatus("pipe_done")?.isRunning)
    assertEquals(false, StreamingPipelineRegistry.getStatus("pipe_done")?.isRunning)

    // Finished well: nothing left to flush.
    assertEquals(Unit, StreamingPipelineRegistry.flush("pipe_done").get(1, TimeUnit.SECONDS))
    val resetError = rejection(StreamingPipelineRegistry.reset("pipe_done"))
    assertEquals("PIPELINE_NOT_RUNNING", (resetError as PipelineNotRunningException).code)

    assertTrue(rejection(StreamingPipelineRegistry.flush("pipe_unknown")) is PipelineNotFoundException)
    assertTrue(rejection(StreamingPipelineRegistry.reset("pipe_unknown")) is PipelineNotFoundException)
    assertNull(StreamingPipelineRegistry.getStatus("pipe_unknown"))
  }

  @Test
  fun flushAfterFailure_rejectsWithStoredErrorCode() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker("pipe_failed", error = "out of memory", errorCode = "PUNCTUATION_OUT_OF_MEMORY"),
    ) { done.countDown() }
    assertTrue(done.await(3, TimeUnit.SECONDS))
    awaitRemoved("pipe_failed")

    val status = StreamingPipelineRegistry.getStatus("pipe_failed")
    assertEquals("PUNCTUATION_OUT_OF_MEMORY", status?.errorCode)
    val flushError = rejection(StreamingPipelineRegistry.flush("pipe_failed")) as PipelineNotRunningException
    assertEquals("PUNCTUATION_OUT_OF_MEMORY", flushError.code)
    val resetError = rejection(StreamingPipelineRegistry.reset("pipe_failed")) as PipelineNotRunningException
    assertEquals("PUNCTUATION_OUT_OF_MEMORY", resetError.code)
  }

  @Test
  fun removeOnStopPath_recordsFinishedState() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_stop_path")
    StreamingPipelineRegistry.registerAndStart(worker)
    StreamingPipelineRegistry.stop("pipe_stop_path")
    StreamingPipelineRegistry.remove("pipe_stop_path")

    assertNull(StreamingPipelineRegistry.get("pipe_stop_path"))
    assertEquals(false, StreamingPipelineRegistry.getStatus("pipe_stop_path")?.isRunning)
    assertEquals(Unit, StreamingPipelineRegistry.flush("pipe_stop_path").get(1, TimeUnit.SECONDS))
    assertEquals(
      "PIPELINE_NOT_RUNNING",
      (rejection(StreamingPipelineRegistry.reset("pipe_stop_path")) as PipelineNotRunningException).code,
    )
    worker.allowFinish()
  }

  @Test
  fun errorAfterStopOnStopPath_isRecordedAsStopped() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_stop_path_err")
    StreamingPipelineRegistry.registerAndStart(worker)
    StreamingPipelineRegistry.stop("pipe_stop_path_err")
    worker.error = "aborted by stop"
    worker.errorCode = "STT_FAILED"
    StreamingPipelineRegistry.remove("pipe_stop_path_err")

    assertNull(StreamingPipelineRegistry.getStatus("pipe_stop_path_err")?.error)
    assertEquals(
      "PIPELINE_NOT_RUNNING",
      (rejection(StreamingPipelineRegistry.reset("pipe_stop_path_err")) as PipelineNotRunningException).code,
    )
    worker.allowFinish()
  }

  @Test
  fun errorBeforeStop_isKeptInFinishedStatus() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_err_stop_status")
    worker.error = "out of memory"
    worker.errorCode = "STT_OUT_OF_MEMORY"
    StreamingPipelineRegistry.registerAndStart(worker) { done.countDown() }
    StreamingPipelineRegistry.stop("pipe_err_stop_status")
    worker.allowFinish()
    assertTrue(done.await(3, TimeUnit.SECONDS))
    awaitRemoved("pipe_err_stop_status")

    val status = StreamingPipelineRegistry.getStatus("pipe_err_stop_status")
    assertEquals("STT_OUT_OF_MEMORY", status?.errorCode)
    assertEquals(
      "STT_OUT_OF_MEMORY",
      (rejection(StreamingPipelineRegistry.flush("pipe_err_stop_status")) as PipelineNotRunningException).code,
    )
  }

  @Test
  fun errorAfterStop_isNotKeptInFinishedStatus() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_stop_err_status")
    StreamingPipelineRegistry.registerAndStart(worker) { done.countDown() }
    StreamingPipelineRegistry.stop("pipe_stop_err_status")
    worker.error = "aborted by stop"
    worker.errorCode = "STT_FAILED"
    worker.allowFinish()
    assertTrue(done.await(3, TimeUnit.SECONDS))
    awaitRemoved("pipe_stop_err_status")

    assertNull(StreamingPipelineRegistry.getStatus("pipe_stop_err_status")?.error)
    assertEquals(Unit, StreamingPipelineRegistry.flush("pipe_stop_err_status").get(1, TimeUnit.SECONDS))
    assertEquals(
      "PIPELINE_NOT_RUNNING",
      (rejection(StreamingPipelineRegistry.reset("pipe_stop_err_status")) as PipelineNotRunningException).code,
    )
  }

  @Test
  fun finishedStates_areBounded_oldestIsEvicted() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    for (i in 0..256) {
      val id = "pipe_evict_$i"
      StreamingPipelineRegistry.registerAndStart(ImmediateFinishWorker(id))
      awaitRemoved(id)
    }
    // 257 finished pipelines: the first is dropped and unknown again, the second is still kept.
    assertNull(StreamingPipelineRegistry.getStatus("pipe_evict_0"))
    assertTrue(rejection(StreamingPipelineRegistry.flush("pipe_evict_0")) is PipelineNotFoundException)
    assertNotNull(StreamingPipelineRegistry.getStatus("pipe_evict_1"))
    assertNotNull(StreamingPipelineRegistry.getStatus("pipe_evict_256"))
  }

  @Test
  fun stop_reportsStoppedReason() {
    val done = CountDownLatch(1)
    val reason = CopyOnWriteArrayList<String>()

    StreamingPipelineRegistry.completionPoster = { block -> block() }

    val worker = LatchRunningWorker("pipe_stop")
    StreamingPipelineRegistry.registerAndStart(worker) { completion ->
      reason.add(completion.reason)
      done.countDown()
    }

    assertNotNull(StreamingPipelineRegistry.get("pipe_stop"))
    StreamingPipelineRegistry.stop("pipe_stop")
    worker.allowFinish()

    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals(listOf("stopped"), reason.toList())
  }

  @Test
  fun anOutputFinalizedUnderThePipelineCompletesWithItsOwnReason() {
    val done = CountDownLatch(1)
    val got = CopyOnWriteArrayList<StreamingPipelineCompletion>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker("pipe_out_final", outputFinalized = true),
    ) { c ->
      got.add(c)
      done.countDown()
    }
    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals("outputFinalized", got[0].reason)
    assertNull(got[0].error)
    assertNull(got[0].errorCode)
  }

  @Test
  fun aFailureWinsOverAFinalizedOutput() {
    val done = CountDownLatch(1)
    val got = CopyOnWriteArrayList<StreamingPipelineCompletion>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker("pipe_out_final_err", "boom", "STT_TRANSCRIBE_FAILED", outputFinalized = true),
    ) { c ->
      got.add(c)
      done.countDown()
    }
    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals("error", got[0].reason)
  }

  @Test
  fun errorBeforeStop_isReportedWithCode() {
    val done = CountDownLatch(1)
    val got = CopyOnWriteArrayList<StreamingPipelineCompletion>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }

    val worker = LatchRunningWorker("pipe_err_then_stop")
    worker.error = "out of memory"
    worker.errorCode = "STT_OUT_OF_MEMORY"
    StreamingPipelineRegistry.registerAndStart(worker) { c ->
      got.add(c)
      done.countDown()
    }
    StreamingPipelineRegistry.stop("pipe_err_then_stop")
    worker.allowFinish()

    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals("error", got[0].reason)
    assertEquals("STT_OUT_OF_MEMORY", got[0].errorCode)
    assertEquals("out of memory", got[0].error)
  }

  @Test
  fun errorAfterStop_stillReportsStopped() {
    val done = CountDownLatch(1)
    val got = CopyOnWriteArrayList<StreamingPipelineCompletion>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }

    val worker = LatchRunningWorker("pipe_stop_then_err")
    StreamingPipelineRegistry.registerAndStart(worker) { c ->
      got.add(c)
      done.countDown()
    }
    StreamingPipelineRegistry.stop("pipe_stop_then_err")
    worker.error = "aborted by stop"
    worker.errorCode = "STT_FAILED"
    worker.allowFinish()

    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals("stopped", got[0].reason)
  }

  @Test
  fun endedButNotYetRemoved_flushAndResetAnswerLikeAfterRemoval() {
    val held = CopyOnWriteArrayList<() -> Unit>()
    val posted = CountDownLatch(2)
    StreamingPipelineRegistry.completionPoster = { block -> held.add(block); posted.countDown() }
    StreamingPipelineRegistry.registerAndStart(ImmediateFinishWorker("pipe_held_ok"))
    StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker("pipe_held_failed", error = "out of memory", errorCode = "STT_OUT_OF_MEMORY"),
    )
    assertTrue(posted.await(3, TimeUnit.SECONDS))
    // The completion block is held: both pipelines ended but are still registered.
    assertNotNull(StreamingPipelineRegistry.get("pipe_held_ok"))
    assertNotNull(StreamingPipelineRegistry.get("pipe_held_failed"))

    assertEquals(Unit, StreamingPipelineRegistry.flush("pipe_held_ok").get(1, TimeUnit.SECONDS))
    assertEquals(
      "PIPELINE_NOT_RUNNING",
      (rejection(StreamingPipelineRegistry.reset("pipe_held_ok")) as PipelineNotRunningException).code,
    )
    assertEquals(
      "STT_OUT_OF_MEMORY",
      (rejection(StreamingPipelineRegistry.flush("pipe_held_failed")) as PipelineNotRunningException).code,
    )
    assertEquals(
      "STT_OUT_OF_MEMORY",
      (rejection(StreamingPipelineRegistry.reset("pipe_held_failed")) as PipelineNotRunningException).code,
    )

    held.forEach { it() }
    awaitRemoved("pipe_held_ok")
    awaitRemoved("pipe_held_failed")
    // Same answers after the removal.
    assertEquals(Unit, StreamingPipelineRegistry.flush("pipe_held_ok").get(1, TimeUnit.SECONDS))
    assertEquals(
      "STT_OUT_OF_MEMORY",
      (rejection(StreamingPipelineRegistry.flush("pipe_held_failed")) as PipelineNotRunningException).code,
    )
  }

  @Test
  fun stopOnEndedWorker_recordsNoRequest() {
    val held = CopyOnWriteArrayList<() -> Unit>()
    val posted = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> held.add(block); posted.countDown() }
    val worker = LatchRunningWorker("pipe_ended_stop")
    StreamingPipelineRegistry.registerAndStart(worker)
    worker.allowFinish()
    assertTrue(posted.await(3, TimeUnit.SECONDS))

    // Ended, removal pending: a stop now must not leave a request that hides a later error.
    StreamingPipelineRegistry.stop("pipe_ended_stop")
    worker.error = "late failure"
    worker.errorCode = "STT_FAILED"
    assertEquals(
      "STT_FAILED",
      (rejection(StreamingPipelineRegistry.flush("pipe_ended_stop")) as PipelineNotRunningException).code,
    )
    held.forEach { it() }
  }

  @Test
  fun storedFailureCode_usesTheStoredCodeThenFallback() {
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    StreamingPipelineRegistry.registerAndStart(
      ImmediateFinishWorker(
        "pipe_prov",
        error = "STT_PROVIDER_FAILED: boom (execution provider coreml)",
        errorCode = "STT_PROVIDER_FAILED",
      ),
    )
    awaitRemoved("pipe_prov")
    assertEquals(
      "STT_PROVIDER_FAILED",
      (rejection(StreamingPipelineRegistry.flush("pipe_prov")) as PipelineNotRunningException).code,
    )
    StreamingPipelineRegistry.registerAndStart(ImmediateFinishWorker("pipe_blank", error = "boom", errorCode = " "))
    awaitRemoved("pipe_blank")
    assertEquals(
      "PIPELINE_FAILED",
      (rejection(StreamingPipelineRegistry.reset("pipe_blank")) as PipelineNotRunningException).code,
    )
  }

  @Test
  fun stopRequest_isKeptWhenEntryWasRemovedWhileWorkerStillRuns() {
    val done = CountDownLatch(1)
    val reason = CopyOnWriteArrayList<String>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_removed_running")
    StreamingPipelineRegistry.registerAndStart(worker) { c ->
      reason.add(c.reason)
      done.countDown()
    }
    // The entry goes between stop's status snapshot and its request insert; the worker still runs.
    worker.onFirstStatus = { StreamingPipelineRegistry.remove("pipe_removed_running") }
    StreamingPipelineRegistry.stop("pipe_removed_running")
    assertNull(StreamingPipelineRegistry.get("pipe_removed_running"))
    assertEquals(false, StreamingPipelineRegistry.isCompletionHandled(worker))
    worker.allowFinish()

    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals(listOf("stopped"), reason.toList())
  }

  @Test
  fun aWorkerWhoseEngineWentAwayEndsAsStoppedWithoutAnError() {
    val done = CountDownLatch(1)
    val completions = CopyOnWriteArrayList<StreamingPipelineCompletion>()
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_engine_gone")
    StreamingPipelineRegistry.registerAndStart(worker) { c ->
      completions.add(c)
      done.countDown()
    }
    // The worker's own thread notes the end (no join) and finishes with no error recorded.
    StreamingPipelineRegistry.noteStopped("pipe_engine_gone")
    worker.allowFinish()
    assertTrue(done.await(3, TimeUnit.SECONDS))
    assertEquals(1, completions.size)
    assertEquals("stopped", completions[0].reason)
    assertNull(completions[0].error)
    assertNull(completions[0].errorCode)
  }

  @Test
  fun noteStoppedOfAnUnknownPipelineIsANoOp() {
    StreamingPipelineRegistry.noteStopped("pipe_never_registered")
    assertNull(StreamingPipelineRegistry.get("pipe_never_registered"))
  }

  @Test
  fun stopRequest_isDroppedOnceCompletionCleanupFinished() {
    val done = CountDownLatch(1)
    StreamingPipelineRegistry.completionPoster = { block -> block() }
    val worker = LatchRunningWorker("pipe_cleanup_done")
    StreamingPipelineRegistry.registerAndStart(worker) { done.countDown() }
    worker.allowFinish()
    assertTrue(done.await(3, TimeUnit.SECONDS))
    awaitRemoved("pipe_cleanup_done")
    val deadline = System.currentTimeMillis() + 3000
    while (!StreamingPipelineRegistry.isCompletionHandled(worker) && System.currentTimeMillis() < deadline) {
      Thread.sleep(5)
    }
    assertTrue(StreamingPipelineRegistry.isCompletionHandled(worker))
  }

  @Test
  fun failureCode_isTheStoredCodeNeverTheText() {
    val provider = "STT_PROVIDER_FAILED: boom (execution provider coreml)"
    assertEquals("STT_OUT_OF_MEMORY", streamingPipelineFailureCode("STT_OUT_OF_MEMORY", provider))
    assertEquals("STT_PROVIDER_FAILED", streamingPipelineFailureCode("STT_PROVIDER_FAILED", provider))
    // A message is never read for a code.
    assertEquals("PIPELINE_FAILED", streamingPipelineFailureCode(null, provider))
    assertEquals("STT_FAILED", streamingPipelineFailureCode("STT_FAILED", "boom"))
    assertEquals("PIPELINE_FAILED", streamingPipelineFailureCode("  ", "boom"))
    assertEquals("PIPELINE_FAILED", streamingPipelineFailureCode(null, null))
  }

  /** Waits until the registry dropped the pipeline (the completion callback runs before that). */
  private fun awaitRemoved(pipelineId: String) {
    val deadline = System.currentTimeMillis() + 3000
    while (StreamingPipelineRegistry.get(pipelineId) != null) {
      assertTrue("pipeline $pipelineId was not removed", System.currentTimeMillis() < deadline)
      Thread.sleep(5)
    }
  }

  private fun rejection(future: CompletableFuture<Unit>): Throwable {
    assertTrue("expected a rejected future", future.isCompletedExceptionally)
    return try {
      future.get(1, TimeUnit.SECONDS)
      fail("expected a rejected future")
      throw IllegalStateException()
    } catch (e: java.util.concurrent.ExecutionException) {
      e.cause!!
    }
  }

  /** Finishes as soon as [start] is called (fast-complete path that triggered the crash). */
  @Test
  fun aWorkerThatStartedButCannotBeWatchedIsStoppedAndLeavesNoEntry() {
    val worker = RunningWorker("pipe_started")
    var started = false
    try {
      StreamingPipelineRegistry.registerAndStart(
        worker,
        onStarted = {
          started = true
          throw IllegalStateException("watcher failed")
        },
      )
      fail("expected the start to fail")
    } catch (e: IllegalStateException) {
      assertEquals("watcher failed", e.message)
    }
    assertTrue(started)
    // The worker ran: the registry stopped and released it, so it frees what it owns itself.
    assertTrue(worker.stopped.get())
    assertTrue(worker.released.get())
    assertNull(StreamingPipelineRegistry.get("pipe_started"))
  }

  /** Runs until stopped; records stop and release. */
  private class RunningWorker(override val pipelineId: String) : StreamingPipelineWorker {
    private val running = AtomicBoolean(false)
    val stopped = AtomicBoolean(false)
    val released = AtomicBoolean(false)

    override val isRunning: Boolean
      get() = running.get()

    override fun start() {
      running.set(true)
    }

    override fun stop() {
      stopped.set(true)
      running.set(false)
    }

    override fun flush(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun reset(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun getStatus(): StreamingPipelineStatus =
      StreamingPipelineStatus(isRunning = running.get(), chunksProcessed = 0, unitsRead = 0, unitsWritten = 0)

    override fun release() {
      released.set(true)
    }
  }

  private class ImmediateFinishWorker(
    override val pipelineId: String,
    private val error: String? = null,
    private val errorCode: String? = null,
    private val outputFinalized: Boolean = false,
  ) : StreamingPipelineWorker {
    private val running = AtomicBoolean(true)
    private val released = AtomicBoolean(false)

    override val isRunning: Boolean
      get() = running.get()

    override fun start() {
      running.set(false)
    }

    override fun stop() {
      running.set(false)
    }

    override fun flush(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun reset(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun getStatus(): StreamingPipelineStatus = StreamingPipelineStatus(
      isRunning = running.get(),
      chunksProcessed = 1,
      unitsRead = 0,
      unitsWritten = 0,
      error = error,
      errorCode = errorCode,
      outputFinalized = outputFinalized,
    )

    override fun release() {
      if (!released.compareAndSet(false, true)) {
        fail("release called more than once")
      }
    }
  }

  /** Stays running until [allowFinish] after an optional [stop]. */
  private class LatchRunningWorker(
    override val pipelineId: String,
  ) : StreamingPipelineWorker {
    private val running = AtomicBoolean(true)
    private val finishGate = CountDownLatch(1)
    private val startCount = AtomicInteger(0)

    @Volatile var error: String? = null
    @Volatile var errorCode: String? = null
    /** Runs once, on the next [getStatus] call. */
    @Volatile var onFirstStatus: (() -> Unit)? = null

    override val isRunning: Boolean
      get() = running.get()

    override fun start() {
      startCount.incrementAndGet()
      Thread({
        finishGate.await(3, TimeUnit.SECONDS)
        running.set(false)
      }, "latch-worker-$pipelineId").start()
    }

    fun allowFinish() {
      finishGate.countDown()
    }

    override fun stop() {
      // keep running until allowFinish so watchCompletion can observe stopRequested
    }

    override fun flush(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun reset(): CompletableFuture<Unit> = CompletableFuture.completedFuture(Unit)

    override fun getStatus(): StreamingPipelineStatus {
      onFirstStatus?.let {
        onFirstStatus = null
        it()
      }
      return currentStatus()
    }

    private fun currentStatus(): StreamingPipelineStatus = StreamingPipelineStatus(
      isRunning = running.get(),
      chunksProcessed = 0,
      unitsRead = 0,
      unitsWritten = 0,
      error = error,
      errorCode = errorCode,
    )

    override fun release() {}
  }
}
