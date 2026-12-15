// The revision check and the actual emit are serialized per buffer, including Sync mode.
// No Android dependencies, so the same delivery path can run in unit tests.
package com.sherpaonnx.textbuffer

import java.util.concurrent.ConcurrentHashMap

internal class PartialRevisionBatch {
  private class State {
    var delivered = Long.MIN_VALUE
    var pending: Map<String, Any?>? = null
  }

  private val buffers = ConcurrentHashMap<String, State>()

  // Only creation can add state. A late writer or queued post cannot resurrect a released id.
  fun register(bufferId: String) {
    buffers.putIfAbsent(bufferId, State())
  }

  fun forget(bufferId: String) {
    buffers.remove(bufferId)
  }

  fun clear() = buffers.clear()

  /** Only a transition from no pending payload to one needs a Handler post. */
  fun offer(bufferId: String, payload: Map<String, Any?>): Boolean {
    val state = buffers[bufferId] ?: return false
    synchronized(state) {
      val pending = state.pending
      val revision = revisionOf(payload)
      if (revision <= state.delivered || (pending != null && revision <= revisionOf(pending))) return false
      state.pending = payload
      return pending == null
    }
  }

  /** Deliver a posted batch or an immediate Sync payload. A mode switch shares the same history. */
  fun deliver(
    bufferId: String,
    immediate: Map<String, Any?>? = null,
    emit: (Map<String, Any?>) -> Unit,
  ) {
    val state = buffers[bufferId] ?: return
    synchronized(state) {
      if (buffers[bufferId] !== state) return
      val pending = state.pending
      val payload = immediate ?: pending ?: return
      val revision = revisionOf(payload)
      if (revision <= state.delivered) return
      if (immediate != null && pending != null && revision <= revisionOf(pending)) return
      state.pending = null
      state.delivered = revision
      emit(payload)
    }
  }

  fun drain(emit: (Map<String, Any?>) -> Unit) {
    for (id in buffers.keys) deliver(id, emit = emit)
  }

  private fun revisionOf(payload: Map<String, Any?>): Long =
    (payload["revision"] as? Number)?.toLong() ?: Long.MIN_VALUE
}
