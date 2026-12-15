// Per-buffer latest-wins batch of pipelineLiveTextPartial payloads. "Latest" is the greater
// revision, not the later arrival: partials of one buffer can reach the batch out of order
// (a nested write inside the engine notify, or two writer threads), and a partial must never go
// backwards for JS. No Android dependency (unit-testable).
package com.sherpaonnx.textbuffer

import java.util.concurrent.ConcurrentHashMap

internal class PartialRevisionBatch {
  private val pending = ConcurrentHashMap<String, Map<String, Any?>>()
  private val scheduled = ConcurrentHashMap.newKeySet<String>()

  /**
   * Keeps [payload] unless the pending one of its buffer has a greater revision.
   * Returns true when the caller must schedule the delivery of the buffer (none was scheduled).
   */
  fun offer(bufferId: String, payload: Map<String, Any?>): Boolean {
    pending.merge(bufferId, payload) { old, new -> if (revisionOf(new) >= revisionOf(old)) new else old }
    return scheduled.add(bufferId)
  }

  /** The delivery of [bufferId] runs: the pending payload (null when cleared meanwhile). */
  fun take(bufferId: String): Map<String, Any?>? {
    scheduled.remove(bufferId)
    return pending.remove(bufferId)
  }

  /** All pending payloads, cleared. */
  fun drain(): List<Map<String, Any?>> {
    val out = ArrayList(pending.values)
    pending.clear()
    scheduled.clear()
    return out
  }

  fun clear() {
    pending.clear()
    scheduled.clear()
  }

  private fun revisionOf(payload: Map<String, Any?>): Long =
    (payload["revision"] as? Number)?.toLong() ?: Long.MIN_VALUE
}
