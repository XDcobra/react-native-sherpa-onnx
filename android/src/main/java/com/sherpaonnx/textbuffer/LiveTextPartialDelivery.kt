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
import java.util.concurrent.ConcurrentHashMap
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
  private val pending = ConcurrentHashMap<String, Map<String, Any?>>()
  private val scheduled = ConcurrentHashMap.newKeySet<String>()
  private val mainHandler = Handler(Looper.getMainLooper())
  private val emitCount = AtomicLong(0)

  /** Installs the native partial emit callback (the module's init, like the iOS constructor). */
  internal fun install(reactContext: ReactApplicationContext) {
    context = reactContext
    TextBufferNative.nativeSetPartialEmitter(true)
  }

  /** Removes the callback of [reactContext]'s module (a newer module's install stays). */
  internal fun uninstall(reactContext: ReactApplicationContext) {
    if (context !== reactContext) return
    context = null
    TextBufferNative.nativeSetPartialEmitter(false)
    pending.clear()
    scheduled.clear()
  }

  fun resetCounters() {
    emitCount.set(0)
  }

  fun emitCount(): Long = emitCount.get()

  /** Called by the shared C++ after its interval gate, on the thread that wrote the text. */
  @JvmStatic
  fun emitFromNative(payload: java.util.HashMap<String, Any?>) {
    val ctx = context ?: return
    when (mode) {
      Mode.Sync -> emitNow(ctx, payload)
      Mode.Batched -> {
        val bufferId = payload["liveBufferId"] as? String ?: return
        pending[bufferId] = payload
        if (!scheduled.add(bufferId)) return
        mainHandler.post {
          scheduled.remove(bufferId)
          val latest = pending.remove(bufferId) ?: return@post
          emitNow(ctx, latest)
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
      val leftovers = HashMap(pending)
      pending.clear()
      scheduled.clear()
      for ((_, payload) in leftovers) {
        emitNow(ctx, payload)
      }
      latch.countDown()
    }
    return latch.await(timeoutMs, TimeUnit.MILLISECONDS)
  }

  private fun emitNow(ctx: ReactApplicationContext, payload: Map<String, Any?>) {
    LiveEvents.emitTextPartial(ctx, payload)
    emitCount.incrementAndGet()
  }
}
