package com.sherpaonnx.lifecycle

import android.util.Log
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import java.util.concurrent.ConcurrentHashMap

/**
 * Shared stop-before-unload for instanceId → pipelineId maps.
 *
 * Callers that own a live/streaming pipeline for a native engine should stop
 * (and optionally remove) the pipeline before [NativeInstanceGate.releaseWhenIdle].
 */
internal object ActivePipelineStop {
  private const val TAG = "SherpaOnnx:pipeline-stop"

  /**
   * @param removeFromRegistry true = VAD-style explicit [StreamingPipelineRegistry.remove];
   *   false = Enh/Sep-style stop + poll until watchCompletion drops the entry.
   * @return stopped pipelineId, or null if none was tracked for [instanceId].
   */
  fun stopForInstance(
    instanceId: String,
    activeByInstance: ConcurrentHashMap<String, String>,
    timeoutMs: Long = 120_000L,
    removeFromRegistry: Boolean = false,
  ): String? {
    val pipelineId = activeByInstance.remove(instanceId) ?: return null
    try {
      StreamingPipelineRegistry.stop(pipelineId)
    } catch (e: Exception) {
      logW("stop failed instanceId=$instanceId pipelineId=$pipelineId msg=${e.message}")
    }
    if (removeFromRegistry) {
      try {
        StreamingPipelineRegistry.remove(pipelineId)
      } catch (e: Exception) {
        logW("remove failed instanceId=$instanceId pipelineId=$pipelineId msg=${e.message}")
      }
      return pipelineId
    }
    awaitPipelineStopped(pipelineId, timeoutMs)
    return pipelineId
  }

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
