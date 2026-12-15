package com.sherpaonnx.lifecycle

import java.util.concurrent.CompletableFuture
import java.util.concurrent.Executor
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

/**
 * Runs model init and unload work off the React Native native-modules thread.
 *
 * A model load can take many seconds on a weak phone; run inline it blocks every other
 * native-module call of the app (recorder stop, progress events, ...). Blocks submitted
 * with the same key run one after the other in submission order, so an unload or a second
 * init for an instance that is still loading waits for the load to finish and then acts on
 * the finished instance (no unload of a half-built engine, no leaked engine). Blocks with
 * different keys run in parallel.
 *
 * A block must settle its own promise; anything it throws is swallowed here so one failing
 * block never stalls the chain behind it. Pass [onUncaught] to log what was swallowed.
 *
 * After [shutdown] a block that was accepted but has not been handed to the pool yet (it waits
 * behind a running block of its key) can no longer run: its `onDropped` runs instead, on the thread
 * that finished its predecessor, so whatever the block held (a lease, a handle) is freed and its
 * promise settles. A block is therefore either run or dropped, never silently lost.
 */
internal class InstanceSerialRunner(
  threadName: String,
  private val onUncaught: (Throwable) -> Unit = {},
) {
  private val pool: ExecutorService = Executors.newCachedThreadPool { r ->
    Thread(r, threadName).apply { isDaemon = true }
  }
  private val tails = HashMap<String, CompletableFuture<Void?>>()

  /**
   * @param onDropped runs instead of [block] when the pool was shut down before the block started
   * (see the class comment); it must not throw (a throw is swallowed like one of a block).
   * @return false if the runner was shut down and the block was not run.
   */
  fun run(key: String, onDropped: () -> Unit = {}, block: () -> Unit): Boolean {
    synchronized(tails) {
      // CompletableFuture swallows a rejected submission, so check up front.
      if (pool.isShutdown) return false
      val previous = tails[key] ?: CompletableFuture.completedFuture(null)
      val next: CompletableFuture<Void?>
      val dropped = java.util.concurrent.atomic.AtomicBoolean(false)
      // The pool refuses the stage once it is shut down: the stage then runs inline on the finishing
      // thread, flagged as dropped, so it frees what it holds instead of vanishing.
      val executor = Executor { task ->
        try {
          pool.execute(task)
        } catch (_: RejectedExecutionException) {
          dropped.set(true)
          task.run()
        }
      }
      try {
        next = previous.handleAsync({ _, _ ->
          try {
            if (dropped.get()) onDropped() else block()
          } catch (t: Throwable) {
            try {
              onUncaught(t)
            } catch (_: Throwable) {
            }
          }
          null
        }, executor)
      } catch (_: RejectedExecutionException) {
        return false
      }
      tails[key] = next
      next.whenComplete { _, _ ->
        synchronized(tails) {
          if (tails[key] === next) tails.remove(key)
        }
      }
    }
    return true
  }

  /** Lets queued and running blocks finish, refuses new ones. */
  fun shutdown() {
    pool.shutdown()
  }

  /** Refuses new blocks and interrupts running ones. */
  fun shutdownNow() {
    pool.shutdownNow()
  }
}
