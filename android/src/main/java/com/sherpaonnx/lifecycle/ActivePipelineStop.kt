package com.sherpaonnx.lifecycle

import android.util.Log
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import java.util.concurrent.ConcurrentHashMap

/**
 * Shared stop-for-replace for instanceId → pipelineId maps.
 */
internal object ActivePipelineStop {
  private const val TAG = "SherpaOnnx:pipeline-stop"

  /**
   * Stops the pipeline of [instanceId] for a start that replaces it and waits until the registry
   * dropped it.
   *
   * @return true when none was tracked or it stopped; false when it still runs after
   *   [timeoutMs] (it stays tracked): the new start must not run next to it on the same engine.
   */
  fun stopForReplace(
    instanceId: String,
    activeByInstance: ConcurrentHashMap<String, String>,
    timeoutMs: Long = 120_000L,
  ): Boolean {
    val pipelineId = activeByInstance[instanceId] ?: return true
    try {
      StreamingPipelineRegistry.stop(pipelineId)
    } catch (e: Exception) {
      logW("stop failed instanceId=$instanceId pipelineId=$pipelineId msg=${e.message}")
    }
    if (!awaitPipelineStopped(pipelineId, timeoutMs)) return false
    activeByInstance.remove(instanceId, pipelineId)
    return true
  }

  private fun awaitPipelineStopped(pipelineId: String, timeoutMs: Long): Boolean {
    val deadline = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < deadline) {
      if (StreamingPipelineRegistry.get(pipelineId) == null) {
        return true
      }
      try {
        Thread.sleep(50)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
        return StreamingPipelineRegistry.get(pipelineId) == null
      }
    }
    logW("await timeout pipelineId=$pipelineId timeoutMs=$timeoutMs stillRegistered=true")
    return false
  }

  private fun logW(msg: String) {
    try {
      Log.w(TAG, msg)
    } catch (_: Throwable) {
      System.err.println("W/$TAG: $msg")
    }
  }
}
