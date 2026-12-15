package com.sherpaonnx.audiotagging.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.os.SystemClock
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.audiotagging.core.AudioTaggingErrorCodes
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.bridge.typedOptionMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError

internal class SherpaOnnxAudioTaggingHelper {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines()

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  /**
   * The instance first: throws [NativeCodedException] (`AUDIO_TAGGING_INVALID_ARGUMENT` for a blank
   * id, `AUDIO_TAGGING_INSTANCE_NOT_FOUND` for an id without a usable engine). Returns the default
   * topK the engine resolved at its init (the native side owns it).
   */
  internal fun checkInstance(instanceId: String): Int {
    @Suppress("UNCHECKED_CAST")
    val info = nativeInstanceInfo(instanceId) as? HashMap<String, Any>
      ?: throw IllegalStateException("nativeInstanceInfo returned null")
    return (info["defaultTopK"] as? Number)?.toInt() ?: throw IllegalStateException("defaultTopK missing")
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
    @Suppress("UNCHECKED_CAST")
    val raw = nativeCompute(instanceId, samples, sampleRate, topK) as? HashMap<String, Any>
      ?: throw IllegalStateException("nativeCompute returned null")
    val success = raw["success"] as? Boolean ?: false
    if (!success) {
      ProviderErrors.throwIfProviderFailure(raw)
      val err = raw["error"] as? String ?: "compute failed"
      NativeFailures.throwIfOutOfMemory(raw, err)
      (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
      throw IllegalStateException(err)
    }
    @Suppress("UNCHECKED_CAST")
    val events = raw["events"] as? List<*>
    return mapEvents(events)
  }

  private fun mapEvents(events: List<*>?): List<Map<String, Any>> {
    if (events == null) return emptyList()
    val out = ArrayList<Map<String, Any>>(events.size)
    for (item in events) {
      @Suppress("UNCHECKED_CAST")
      val map = item as? Map<String, Any> ?: continue
      val name = map["name"] as? String ?: ""
      val index = (map["index"] as? Number)?.toInt() ?: 0
      val prob = (map["prob"] as? Number)?.toDouble() ?: 0.0
      out.add(mapOf("name" to name, "index" to index, "prob" to prob))
    }
    return out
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
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      (result["modelType"] as? String)?.let { out.putString("modelType", it) }
      (result["topK"] as? Number)?.let { out.putInt("topK", it.toInt()) }
      ProviderErrors.putExecutionProvider(out, result)
      promise.resolve(out)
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
    val defaultTopK = try {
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
    val audioEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioEntry == null) {
      // Released between the preflight and here.
      promise.reject(
        AudioTaggingErrorCodes.BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioBufferId",
      )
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

    val effectiveTopK = (topK?.toInt() ?: defaultTopK).coerceAtLeast(1)

    run {
      try {
        val t0 = SystemClock.uptimeMillis()
        val sampleRate = audioEntry.sampleRate
        val start: Int
        val end: Int
        val frameCount: Int
        if (!hasStart) {
          start = -1
          end = -1
          frameCount = audioEntry.numSamples
        } else {
          start = kotlin.math.floor(startSample!!).toInt().coerceAtLeast(0)
          val endRaw = kotlin.math.floor(endSample!!).toInt().coerceAtLeast(start)
          end = endRaw.coerceAtMost(audioEntry.numSamples)
          frameCount = (end - start).coerceAtLeast(0)
          if (frameCount == 0) {
            val result = Arguments.createMap()
            result.putArray("events", Arguments.createArray())
            result.putDouble("audioDurationUs", 0.0)
            result.putDouble("elapsedMs", 0.0)
            result.putInt("topK", effectiveTopK)
            promise.resolve(result)
            return@run
          }
          Log.d(
            AudioTaggingErrorCodes.TAG,
            "tagOffline slice instanceId=$instanceId bufferId=$audioBufferId " +
              "startSample=$start endSample=$end frameCount=$frameCount",
          )
        }
        val audioDurationUs =
          com.sherpaonnx.segment.pipeline.SegmentRecord.framesToUs(frameCount.toLong(), sampleRate)

        Log.d(
          AudioTaggingErrorCodes.TAG,
          "tagOffline instanceId=$instanceId bufferId=$audioBufferId " +
            "sampleRate=$sampleRate numSamples=$frameCount topK=$effectiveTopK",
        )

        // One native lease for the whole buffer read and compute call (coded failure when the engine is gone).
        @Suppress("UNCHECKED_CAST")
        val raw = nativeComputeFromBuffer(
          instanceId,
          audioBufferId,
          start,
          end,
          effectiveTopK,
        )
          as? HashMap<String, Any>
          ?: throw IllegalStateException("nativeCompute returned null")
        val success = raw["success"] as? Boolean ?: false
        if (!success) {
          ProviderErrors.throwIfProviderFailure(raw)
          val err = raw["error"] as? String ?: "compute failed"
          NativeFailures.throwIfOutOfMemory(raw, err)
          (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
          throw IllegalStateException(err)
        }
        @Suppress("UNCHECKED_CAST")
        val events = mapEvents(raw["events"] as? List<*>)

        val elapsedMs = (SystemClock.uptimeMillis() - t0).toDouble()
        Log.d(
          AudioTaggingErrorCodes.TAG,
          "tagOffline done instanceId=$instanceId eventCount=${events.size} elapsedMs=$elapsedMs",
        )

        val eventArray = Arguments.createArray()
        for (event in events) {
          val map = Arguments.createMap()
          map.putString("name", event["name"] as? String ?: "")
          map.putInt("index", (event["index"] as? Number)?.toInt() ?: 0)
          map.putDouble("prob", (event["prob"] as? Number)?.toDouble() ?: 0.0)
          eventArray.pushMap(map)
        }

        val result = Arguments.createMap()
        result.putArray("events", eventArray)
        result.putDouble("audioDurationUs", audioDurationUs.toDouble())
        result.putDouble("elapsedMs", elapsedMs)
        result.putInt("topK", effectiveTopK)
        promise.resolve(result)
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
      startSample: Int,
      endSampleExclusive: Int,
      topK: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInstanceInfo(instanceId: String): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
