package com.sherpaonnx.lifecycle

import java.util.concurrent.CompletableFuture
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
 */
internal class InstanceSerialRunner(
  threadName: String,
  private val onUncaught: (Throwable) -> Unit = {},
) {
  private val pool: ExecutorService = Executors.newCachedThreadPool { r ->
    Thread(r, threadName).apply { isDaemon = true }
  }
  private val tails = HashMap<String, CompletableFuture<Void?>>()

  /** @return false if the runner was shut down and the block was not run. */
  fun run(key: String, block: () -> Unit): Boolean {
    synchronized(tails) {
      // CompletableFuture swallows a rejected submission, so check up front.
      if (pool.isShutdown) return false
      val previous = tails[key] ?: CompletableFuture.completedFuture(null)
      val next: CompletableFuture<Void?>
      try {
        next = previous.handleAsync({ _, _ ->
          try {
            block()
          } catch (t: Throwable) {
            try {
              onUncaught(t)
            } catch (_: Throwable) {
            }
          }
          null
        }, pool)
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
