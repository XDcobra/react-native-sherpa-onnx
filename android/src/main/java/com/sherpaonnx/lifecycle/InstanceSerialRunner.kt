package com.sherpaonnx.lifecycle

import java.util.concurrent.CompletableFuture
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

/**
 * Runs model init, unload and run work off the React Native native-modules thread.
 *
 * A model load can take many seconds on a weak phone; run inline it blocks every other
 * native-module call of the app (recorder stop, progress events, ...). Blocks submitted
 * with the same key run one after the other in submission order, so an unload or a second
 * init for an instance that is still loading waits for the load to finish and then acts on
 * the finished instance (no unload of a half-built engine, no leaked engine). Blocks with
 * different keys run in parallel.
 *
 * One exception to "one after the other": a destroy ([runDestroy]) does not wait for the runs
 * queued before it. The native registry's destroy is deferred-free (the id is gone at once, the
 * engine is released when its last running use ends), so waiting for a long run would only delay
 * the answer of a call that must resolve at once. A destroy still waits for every init and destroy
 * submitted before it (it must not race a load), and every block submitted after it waits for it.
 * An init waits for everything before it (the native re-init drains the running uses itself).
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

  /** `all`: ends after everything submitted so far; `life`: after the inits and destroys. */
  private class Tails(val all: CompletableFuture<Void?>, val life: CompletableFuture<Void?>)

  private enum class Kind { RUN, INIT, DESTROY }

  private val tails = HashMap<String, Tails>()

  /** A run or any other work of [key]: after everything submitted before it. @return false if shut down. */
  fun run(key: String, block: () -> Unit): Boolean = submit(key, Kind.RUN, block)

  /** An engine init of [key]: after everything submitted before it. @return false if shut down. */
  fun runInit(key: String, block: () -> Unit): Boolean = submit(key, Kind.INIT, block)

  /** A destroy of [key]: after the inits and destroys before it, not after the runs. @return false if shut down. */
  fun runDestroy(key: String, block: () -> Unit): Boolean = submit(key, Kind.DESTROY, block)

  private fun submit(key: String, kind: Kind, block: () -> Unit): Boolean {
    synchronized(tails) {
      // CompletableFuture swallows a rejected submission, so check up front.
      if (pool.isShutdown) return false
      val done = CompletableFuture.completedFuture<Void?>(null)
      val current = tails[key] ?: Tails(done, done)
      val previous = if (kind == Kind.DESTROY) current.life else current.all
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
      val updated = when (kind) {
        Kind.RUN -> Tails(next, current.life)
        Kind.INIT -> Tails(next, next)
        // Later blocks wait for the earlier runs and for this destroy.
        Kind.DESTROY -> Tails(current.all.thenCombine(next) { _, _ -> null }, next)
      }
      tails[key] = updated
      updated.all.whenComplete { _, _ -> drop(key, updated) }
      updated.life.whenComplete { _, _ -> drop(key, updated) }
    }
    return true
  }

  /** Forgets the tails of [key] once they are the latest and both ended. */
  private fun drop(key: String, expected: Tails) {
    synchronized(tails) {
      if (tails[key] === expected && expected.all.isDone && expected.life.isDone) tails.remove(key)
    }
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
