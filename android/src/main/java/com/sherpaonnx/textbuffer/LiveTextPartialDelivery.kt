// Delivery of pipelineLiveTextPartial: sync vs latest-wins Handler batch (main thread).
// The interval gate (partialEventMinIntervalMs) and the payload are the shared C++ ones
// (txt_dispatch_pipeline_live_text_partial); this object only delivers what arrives.
// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-A4).
package com.sherpaonnx.textbuffer

import android.os.Handler
import android.os.Looper
import com.facebook.react.bridge.ReactApplicationContext
import com.sherpaonnx.events.LiveEvents
import com.sherpaonnx.text.pipeline.TextBufferNative
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong

object LiveTextPartialDelivery {
  enum class Mode {
    /** Baseline: emit on the calling (native) thread immediately. */
    Sync,
    /** Coalesce to latest payload; one main-looper Binder emit per schedule. */
    Batched,
  }

  /** Default Batched; Sync retained for harness A/B.
   * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-A4). */
  @Volatile
  var mode: Mode = Mode.Batched

  @Volatile private var context: ReactApplicationContext? = null
  private val batch = PartialRevisionBatch()
  private val lifecycleLock = Any()
  private val mainHandler = Handler(Looper.getMainLooper())
  private val emitCount = AtomicLong(0)

  /** Installs the native partial emit callback (the module's init, like the iOS constructor). */
  internal fun install(reactContext: ReactApplicationContext) {
    // One step with uninstall: the owner and the native switch never disagree.
    synchronized(lifecycleLock) {
      if (context !== reactContext) batch.clear()
      context = reactContext
      TextBufferNative.nativeSetPartialEmitter(true)
    }
  }

  /** Removes the callback of [reactContext]'s module (a newer module's install stays). */
  internal fun uninstall(reactContext: ReactApplicationContext) {
    synchronized(lifecycleLock) {
      if (context !== reactContext) return
      context = null
      TextBufferNative.nativeSetPartialEmitter(false)
      batch.clear()
    }
  }

  internal fun register(bufferId: String) {
    // A create finishing during teardown must not add state after uninstall cleared it.
    synchronized(lifecycleLock) {
      if (context != null) batch.register(bufferId)
    }
  }

  internal fun forget(bufferId: String) = batch.forget(bufferId)

  fun resetCounters() {
    emitCount.set(0)
  }

  fun emitCount(): Long = emitCount.get()

  /** Called by the shared C++ after its interval gate, on a writer or the interval timer. */
  @JvmStatic
  fun emitFromNative(payload: java.util.HashMap<String, Any?>) {
    val ctx = context ?: return
    val bufferId = payload["liveBufferId"] as? String ?: return
    when (mode) {
      Mode.Sync -> batch.deliver(bufferId, payload) { emitNow(ctx, it) }
      Mode.Batched -> {
        if (!batch.offer(bufferId, payload)) return
        mainHandler.post {
          if (context === ctx) batch.deliver(bufferId) { emitNow(ctx, it) }
        }
      }
    }
  }

  /** Drain batched emits (no-op for Sync). Harness helper for fair e2e wall. */
  fun flushAndEmit(timeoutMs: Long = 2000L): Boolean {
    if (mode != Mode.Batched) return true
    val ctx = context ?: return true
    val latch = CountDownLatch(1)
    mainHandler.post {
      if (context === ctx) batch.drain { emitNow(ctx, it) }
      latch.countDown()
    }
    return latch.await(timeoutMs, TimeUnit.MILLISECONDS)
  }

  private fun emitNow(ctx: ReactApplicationContext, payload: Map<String, Any?>) {
    if (context !== ctx) return
    LiveEvents.emitTextPartial(ctx, payload)
    emitCount.incrementAndGet()
  }
}
