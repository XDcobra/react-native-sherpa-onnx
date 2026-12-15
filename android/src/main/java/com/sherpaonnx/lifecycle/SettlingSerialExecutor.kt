package com.sherpaonnx.lifecycle

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean

/**
 * A single-thread executor whose tasks that never started when it shuts down are not silently
 * dropped: each task is queued with an `onDropped` that settles whatever the caller is waiting on
 * (a promise, a cancel lease). A task that started runs to its end and settles itself.
 *
 * Every task is claimed exactly once, either by the worker thread (it runs) or by [shutdown] or a
 * rejected [execute] (its `onDropped` runs), so a promise is never settled twice.
 */
internal class SettlingSerialExecutor(threadName: String) {
  private class Entry(val task: Runnable, val onDropped: Runnable) {
    val claimed = AtomicBoolean(false)
  }

  private val executor: ExecutorService =
    Executors.newSingleThreadExecutor { runnable -> Thread(runnable, threadName) }
  private val queued = ConcurrentHashMap.newKeySet<Entry>()

  /** Queues [task]. After [shutdown] the task is not queued: [onDropped] runs and this throws. */
  @Throws(RejectedExecutionException::class)
  fun execute(task: Runnable, onDropped: Runnable) {
    val entry = Entry(task, onDropped)
    queued.add(entry)
    try {
      executor.execute {
        if (!entry.claimed.compareAndSet(false, true)) return@execute
        queued.remove(entry)
        task.run()
      }
    } catch (e: RejectedExecutionException) {
      queued.remove(entry)
      // A concurrent shutdown may have settled it already.
      if (entry.claimed.compareAndSet(false, true)) throw e
    }
  }

  /** Stops the thread; every queued task that did not start settles through its `onDropped`. */
  fun shutdown() {
    executor.shutdownNow()
    for (entry in queued.toList()) {
      if (!entry.claimed.compareAndSet(false, true)) continue
      queued.remove(entry)
      entry.onDropped.run()
    }
  }
}
