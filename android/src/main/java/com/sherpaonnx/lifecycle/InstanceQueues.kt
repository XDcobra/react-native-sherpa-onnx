package com.sherpaonnx.lifecycle

/**
 * The two per-instance queues of a migrated engine module.
 *
 * - [lifecycle]: init, re-init (param update) and destroy of one instance, in call order. A
 *   destroy therefore never overtakes an init that is still loading.
 * - [run]: runs of one instance (offline run, live start, chunk call), in call order. A run holds
 *   a registry lease for its whole length.
 *
 * The two never wait for each other: a destroy resolves at once while a run is going on and the
 * engine is freed when the run's lease ends (template v2.1), and a long run never delays an init.
 * Instances with different ids run in parallel on both queues.
 */
internal class InstanceQueues(private val runner: InstanceSerialRunner) {

  /** @return false if the runner was shut down and the block was not run. */
  fun lifecycle(key: String, block: () -> Unit): Boolean = runner.run(key, block)

  /** @return false if the runner was shut down and the block was not run. */
  fun run(key: String, block: () -> Unit): Boolean = runner.run(runKey(key), block)

  companion object {
    /** The run queue key of an instance key; a distinct chain from the lifecycle one. */
    fun runKey(key: String): String = "$key#run"
  }
}
