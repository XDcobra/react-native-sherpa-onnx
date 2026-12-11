package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.lifecycle.ActivePipelineStop
import java.util.concurrent.ConcurrentHashMap

/**
 * The live pipeline of each engine instance, for the busy policy of a start (decided after the
 * buffer check):
 * - a module that runs one stream per instance (STT, KWS, TTS) refuses a second start while
 *   [isRunning] (`<MODULE>_PIPELINE_ALREADY_RUNNING`);
 * - every other module stops the old pipeline first ([stopActive]: stop, record, drop through
 *   the registry), so a start replaces the running one.
 */
internal class InstancePipelines {
  private val active = ConcurrentHashMap<String, String>()

  /** Remembers [pipelineId] as the live pipeline of [instanceId] (after it started). */
  fun track(instanceId: String, pipelineId: String) {
    active[instanceId] = pipelineId
  }

  /** Forgets [pipelineId] when it is still the one of [instanceId] (its completion). */
  fun clear(instanceId: String, pipelineId: String) {
    active.remove(instanceId, pipelineId)
  }

  /** True while the pipeline of [instanceId] is registered and running. */
  fun isRunning(instanceId: String): Boolean {
    val pipelineId = active[instanceId] ?: return false
    return StreamingPipelineRegistry.get(pipelineId)?.isRunning == true
  }

  /**
   * Stops the pipeline of [instanceId] and waits until the registry dropped it. False when it
   * still runs after the wait: the start that replaces it is rejected with the module's
   * `<MODULE>_PIPELINE_ALREADY_RUNNING` instead of running next to it on the same engine.
   */
  fun stopActive(instanceId: String, timeoutMs: Long = STOP_TIMEOUT_MS): Boolean =
    ActivePipelineStop.stopForReplace(
      instanceId = instanceId,
      activeByInstance = active,
      timeoutMs = timeoutMs,
    )

  /** Stops every tracked pipeline (module shutdown). */
  fun stopAll() {
    for (id in active.keys.toList()) stopActive(id)
  }

  private companion object {
    const val STOP_TIMEOUT_MS = 120_000L
  }
}
