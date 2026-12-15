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
  fun lifecycle(key: String, onDropped: () -> Unit = {}, block: () -> Unit): Boolean =
    runner.run(lifecycleKey(key), onDropped, block)

  /**
   * @param onDropped runs instead of [block] when the module shut down while the block was queued
   * (it frees what the caller holds for the run and settles its promise).
   * @return false if the runner was shut down and the block was not run.
   */
  fun run(key: String, onDropped: () -> Unit = {}, block: () -> Unit): Boolean =
    runner.run(runKey(key), onDropped, block)

  companion object {
    /**
     * The runner keys of the two chains of an instance key: a fixed prefix per chain, so the
     * mapping is injective and no instance id (any string) can make a lifecycle key equal to a run
     * key of another instance.
     */
    fun lifecycleKey(key: String): String = "L:$key"

    fun runKey(key: String): String = "R:$key"
  }
}
