package com.sherpaonnx.audiotagging.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.sherpaonnx.bridge.JniWritables
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.audiotagging.core.AudioTaggingErrorCodes
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.bridge.typedOptionMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.bridge.computePayload
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import java.util.concurrent.atomic.AtomicBoolean

internal class SherpaOnnxAudioTaggingHelper(moduleInvalidated: AtomicBoolean) {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines(moduleInvalidated)

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  /**
   * The instance first: throws [NativeCodedException] (`AUDIO_TAGGING_INVALID_ARGUMENT` for a blank
   * id, `AUDIO_TAGGING_INSTANCE_NOT_FOUND` for an id without a usable engine). The effective topK is
   * never read here: every compute result carries it, read under that call's own lease.
   */
  internal fun checkInstance(instanceId: String) {
    nativeCheckInstance(instanceId)
  }

  /**
   * Compute for a live pipeline segment: one native lease per call, so a re-init or destroy of the
   * instance stops the pipeline first (the registry's quiesce step) and waits for the call that runs.
   */
  internal fun computeForLive(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
    topK: Int,
  ): List<Map<String, Any>> {
    val raw = computePayload(nativeCompute(instanceId, samples, sampleRate, topK))
    val events = raw["events"] as? List<*> ?: error("Missing native tagging events")
    return events.map { item ->
      @Suppress("UNCHECKED_CAST")
      item as? Map<String, Any> ?: error("Invalid native tagging event")
    }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (audio_tagging/sherpa-onnx-audio-tagging-init.h: envelope, rows, kind, detect with the
   * quantization or validate), re-inits the id in the engine registry and names the code of a
   * failure (the audio tagging code row).
   */
  fun initializeAudioTagging(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(AudioTaggingErrorCodes.INIT_FAILED, "Audio tagging initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message =
          (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Failed to initialize audio tagging"
        Log.e(AudioTaggingErrorCodes.TAG, "initializeAudioTagging failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: AudioTaggingErrorCodes.INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      promise.resolve(JniWritables.soValueMap(result, AudioTaggingErrorCodes.INIT_FAILED))
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(AudioTaggingErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(AudioTaggingErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      Log.e(AudioTaggingErrorCodes.TAG, "Failed to initialize audio tagging", e)
      promise.reject(
        AudioTaggingErrorCodes.INIT_FAILED,
        "Failed to initialize audio tagging: ${e.message}",
        e,
      )
    }
  }

  fun tagAudioOffline(
    instanceId: String,
    audioBufferId: String,
    topK: Double?,
    startSample: Double?,
    endSample: Double?,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      checkInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }

    // One shared preflight (kind, existence, not empty), the same on both platforms.
    try {
      OfflineRun.preflight(OfflineRun.AUDIO_TAGGING, audioBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val hasStart = startSample != null
    val hasEnd = endSample != null
    if (hasStart != hasEnd) {
      promise.reject(
        AudioTaggingErrorCodes.INVALID_ARGUMENT,
        "startSample and endSample must both be provided or both omitted",
      )
      return
    }

    // 0 = the call sets none: native takes the engine default under the compute lease and echoes the
    // effective topK in the result.
    val requestedTopK = topK?.toInt()?.coerceAtLeast(1) ?: 0

    run {
      try {
        // One native lease for the whole buffer read and compute call (coded failure when the engine is gone).
        val raw = computePayload(nativeComputeFromBuffer(
          instanceId,
          audioBufferId,
          hasStart,
          startSample ?: 0.0,
          endSample ?: 0.0,
          requestedTopK,
        ))
        check(raw["topK"] is Number) { "native result carries no topK" }
        val events = raw["events"] as? List<*> ?: error("Missing native tagging events")
        Log.d(
          AudioTaggingErrorCodes.TAG,
          "tagOffline done instanceId=$instanceId eventCount=${events.size} elapsedMs=${raw["elapsedMs"]}",
        )
        promise.resolve(JniWritables.soValueMap(raw, AudioTaggingErrorCodes.TAG_FAILED))
      } catch (e: NativeCodedException) {
        // The audio buffer itself failed (missing, file changed in place, bad range).
        rejectCoded(promise, e)
      } catch (e: OutOfMemoryError) {
        Log.e(AudioTaggingErrorCodes.TAG, "OOM during audio tagging", e)
        promise.reject(
          AudioTaggingErrorCodes.OUT_OF_MEMORY,
          OfflineOomError.message("audio-tagging"),
          e,
        )
      } catch (e: NativeOutOfMemoryException) {
        Log.e(AudioTaggingErrorCodes.TAG, "OOM during audio tagging (native): ${e.message}", e)
        promise.reject(
          AudioTaggingErrorCodes.OUT_OF_MEMORY,
          OfflineOomError.message("audio-tagging", e.message),
          e,
        )
      } catch (e: Exception) {
        Log.e(AudioTaggingErrorCodes.TAG, "Audio tagging failed", e)
        if (ProviderErrors.rejectIfProviderFailure(promise, e)) return@run
        promise.reject(
          AudioTaggingErrorCodes.TAG_FAILED,
          "Audio tagging failed: ${e.message}",
          e,
        )
      }
    }
  }

  fun destroyAudioTagging(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(AudioTaggingErrorCodes.DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  companion object {
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeCompute(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
      topK: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeComputeFromBuffer(
      instanceId: String,
      bufferId: String,
      hasRange: Boolean,
      startSample: Double,
      endSample: Double,
      topK: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
