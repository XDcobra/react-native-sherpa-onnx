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

  private val batch = PartialRevisionBatch<ReactApplicationContext>()
  private val lifecycleLock = Any()
  private val mainHandler = Handler(Looper.getMainLooper())
  private val emitCount = AtomicLong(0)

  /** Installs the native text event callbacks during module initialization. */
  internal fun install(reactContext: ReactApplicationContext) {
    // One step with uninstall: the owner and the native switch never disagree.
    synchronized(lifecycleLock) {
      batch.context = reactContext
      TextBufferNative.nativeSetEventEmitters(true)
    }
  }

  /** Removes the callback of [reactContext]'s module (a newer module's install stays). */
  internal fun uninstall(reactContext: ReactApplicationContext) {
    synchronized(lifecycleLock) {
      if (batch.context !== reactContext) return
      batch.context = null
      TextBufferNative.nativeSetEventEmitters(false)
    }
  }

  internal fun register(bufferId: String) = batch.register(bufferId)

  internal fun forget(bufferId: String) = batch.forget(bufferId)

  fun resetCounters() {
    emitCount.set(0)
  }

  fun emitCount(): Long = emitCount.get()

  /** Called by the shared C++ after its interval gate, on a writer or the interval timer. */
  @JvmStatic
  fun emitFromNative(payload: java.util.HashMap<String, Any?>) {
    if (batch.context == null) return
    val bufferId = payload["liveBufferId"] as? String ?: return
    when (mode) {
      Mode.Sync -> batch.deliver(bufferId, payload, ::emitNow)
      Mode.Batched -> {
        batch.offer(bufferId, payload) {
          mainHandler.post { batch.deliver(bufferId, emit = ::emitNow) }
        }
      }
    }
  }

  /** The native commit drainer calls this in index order for each buffer. */
  @JvmStatic
  fun emitSegmentFromNative(payload: java.util.HashMap<String, Any?>) {
    val ctx = batch.context ?: return
    // Always enqueue so a commit on the main thread cannot pass an earlier post.
    mainHandler.post {
      if (batch.context === ctx) LiveEvents.emitTextSegmentAppended(ctx, payload)
    }
  }

  /** Drain batched emits (no-op for Sync). Harness helper for fair e2e wall. */
  fun flushAndEmit(timeoutMs: Long = 2000L): Boolean {
    if (mode != Mode.Batched) return true
    val ctx = batch.context ?: return true
    val latch = CountDownLatch(1)
    val posted = mainHandler.post {
      if (batch.context === ctx) batch.drain(::emitNow)
      latch.countDown()
    }
    return posted && latch.await(timeoutMs, TimeUnit.MILLISECONDS)
  }

  private fun emitNow(ctx: ReactApplicationContext, payload: Map<String, Any?>) {
    if (batch.context !== ctx) return
    LiveEvents.emitTextPartial(ctx, payload)
    emitCount.incrementAndGet()
  }
}
