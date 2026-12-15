package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineWorker
import com.sherpaonnx.lifecycle.ActivePipelineStop
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The live pipeline of each engine instance, for the busy policy of a start (decided after the
 * buffer check):
 * - a module that runs one stream per instance (STT, KWS, TTS) refuses a second start while
 *   [isRunning] (`<MODULE>_PIPELINE_ALREADY_RUNNING`);
 * - every other module stops the old pipeline first ([replaceActive]: stop, record, drop through
 *   the registry), so a start replaces the running one.
 *
 * A start also [reserve]s the instance before it leases anything and commits once its worker is
 * registered (the rule of common/SoStartReservations.h): the quiesce of a destroy or re-init
 * ([stopActive]) revokes the reservations first, so a start that was on its way stops its own
 * worker instead of surviving the quiesce.
 *
 * This is the Kotlin twin of the C++ common/SoStartReservations.h (iOS only): Android live starts are
 * Kotlin, and a C++ copy would add JNI round-trips to every start for no behaviour win. Parity:
 * liveStartReservationOrder.test.ts and InstancePipelinesReservationTest (docs/engine-lifecycle.md).
 */
internal class InstancePipelines(private val moduleInvalidated: AtomicBoolean = AtomicBoolean(false)) {
  private val active = ConcurrentHashMap<String, String>()
  private val reservationLock = Any()
  private val reservations = HashMap<String, MutableSet<Long>>()
  private var lastToken = 0L

  /** Bind every watcher to the module that queued this start, even across a reload. */
  fun registerAndStart(
    worker: StreamingPipelineWorker,
    onStarted: (() -> Unit)? = null,
    onCompleted: ((StreamingPipelineCompletion) -> Unit)? = null,
  ): String = StreamingPipelineRegistry.registerAndStart(worker, moduleInvalidated, onStarted, onCompleted)

  /** The reservation of one start; close it (use) when the start returns, commit after the worker is registered. */
  inner class Reservation internal constructor(
    private val instanceId: String,
    private val token: Long,
  ) : AutoCloseable {
    private var done = false

    /**
     * Records [pipelineId] (its worker is registered) as the pipeline of the instance. False when
     * a quiesce ran since the reservation and may have missed the worker: the pipeline is not
     * tracked and the caller stops its worker and answers the instance code.
     */
    fun commit(pipelineId: String): Boolean {
      if (done) return false
      done = true
      // Tracked first, released second: a revoke after the release sees the tracked pipeline; a
      // revoke before it makes the release fail and the pipeline is untracked again.
      track(instanceId, pipelineId)
      // A queued start can register after module shutdown. Its caller
      // must stop it even when no per-instance quiesce saw the reservation.
      if (release(instanceId, token) && !moduleInvalidated.get()) return true
      clear(instanceId, pipelineId)
      return false
    }

    override fun close() {
      if (done) return
      done = true
      release(instanceId, token)
    }
  }

  /** A start announces itself, before any lease (see the class doc). */
  fun reserve(instanceId: String): Reservation = synchronized(reservationLock) {
    val token = ++lastToken
    reservations.getOrPut(instanceId) { HashSet() }.add(token)
    Reservation(instanceId, token)
  }

  private fun release(instanceId: String, token: Long): Boolean = synchronized(reservationLock) {
    val open = reservations[instanceId] ?: return false
    val valid = open.remove(token)
    if (open.isEmpty()) reservations.remove(instanceId)
    valid
  }

  private fun revoke(instanceId: String) {
    synchronized(reservationLock) { reservations.remove(instanceId) }
  }

  /** Remembers [pipelineId] as the live pipeline of [instanceId] (after it started). */
  fun track(instanceId: String, pipelineId: String) {
    active[instanceId] = pipelineId
  }

  /** Forgets [pipelineId] when it is still the one of [instanceId] (its completion). */
  fun clear(instanceId: String, pipelineId: String) {
    active.remove(instanceId, pipelineId)
  }

  /** The pipeline [instanceId] currently tracks, if any. */
  fun pipelineOf(instanceId: String): String? = active[instanceId]

  /** True when some instance tracks [pipelineId]. */
  fun isTracked(pipelineId: String): Boolean = active.containsValue(pipelineId)

  /** Forgets [pipelineId] whichever instance tracks it; returns that instance id. */
  fun clearPipeline(pipelineId: String): String? {
    var removed: String? = null
    active.entries.removeIf { entry ->
      val match = entry.value == pipelineId
      if (match) removed = entry.key
      match
    }
    return removed
  }

  /** True while the pipeline of [instanceId] is registered and running. */
  fun isRunning(instanceId: String): Boolean {
    val pipelineId = active[instanceId] ?: return false
    return StreamingPipelineRegistry.get(pipelineId)?.isRunning == true
  }

  /**
   * The quiesce of a destroy or re-init: revokes the starts that are on their way, then stops the
   * pipeline of [instanceId] like [replaceActive] does.
   */
  fun stopActive(instanceId: String, timeoutMs: Long = STOP_TIMEOUT_MS): Boolean {
    revoke(instanceId)
    return replaceActive(instanceId, timeoutMs)
  }

  /**
   * Stops the pipeline of [instanceId] and waits until the registry dropped it. False when it
   * still runs after the wait: the start that replaces it is rejected with the module's
   * `<MODULE>_PIPELINE_ALREADY_RUNNING` instead of running next to it on the same engine. A start
   * that replaces the old pipeline calls this one (it must not revoke its own reservation).
   */
  fun replaceActive(instanceId: String, timeoutMs: Long = STOP_TIMEOUT_MS): Boolean =
    ActivePipelineStop.stopForReplace(
      instanceId = instanceId,
      activeByInstance = active,
      timeoutMs = timeoutMs,
    )

  /** Module shutdown only. Watchers stop registered workers and a late commit fails. */
  fun stopAll() {
    StreamingPipelineRegistry.invalidate(moduleInvalidated)
  }

  private companion object {
    const val STOP_TIMEOUT_MS = 120_000L
  }
}
