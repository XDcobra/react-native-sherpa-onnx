package com.sherpaonnx.separation.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.facebook.react.bridge.WritableNativeMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.separation.core.SeparationErrorCodes
import com.sherpaonnx.separation.core.SeparationProgressCallback
import com.sherpaonnx.separation.pipeline.SeparationOfflineLivePipelineWorker
import java.util.UUID

internal class SherpaOnnxSeparationHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectSeparationModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?,
) {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  private val livePipelines = InstancePipelines()

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  fun detectSeparationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    try {
      val result = nativeDetectSeparationModel(
        modelDir.ifBlank { null },
        assetName,
        modelType ?: "auto",
        quantization,
      )
      if (result == null) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_DETECT_FAILED,
          "Separation model detection returned null",
        )
        return
      }
      promise.resolve(detectResultToWritable(result))
    } catch (e: Exception) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_DETECT_FAILED,
        "Separation model detection failed: ${e.message}",
        e,
      )
    }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (separation/sherpa-onnx-separation-init.h: envelope, rows, kind, detect or validate), re-inits
   * the id in the engine registry and names the code of a failure (the separation code row).
   */
  fun initializeSeparation(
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
        promise.reject(
          SeparationErrorCodes.SEPARATION_INIT_FAILED,
          "Separation initialization returned null",
        )
        return
      }
      if (result["success"] as? Boolean != true) {
        val message = (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Failed to initialize separation"
        Log.e(SeparationErrorCodes.TAG, "initializeSeparation failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: SeparationErrorCodes.SEPARATION_INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      Log.i(
        SeparationErrorCodes.TAG,
        "initializeSeparation ok: instanceId=$instanceId sampleRate=${result["sampleRate"]} numStems=${result["numStems"]}",
      )
      promise.resolve(initResultToWritable(result))
    } catch (e: Exception) {
      Log.e(SeparationErrorCodes.TAG, "Failed to initialize separation", e)
      promise.reject(
        SeparationErrorCodes.SEPARATION_INIT_FAILED,
        "Failed to initialize separation: ${e.message}",
        e,
      )
    }
  }

  /** Forwards offline separation progress as `separationProgress` events. */
  private fun makeOfflineProgressCallback(
    instanceId: String,
    operationId: String,
  ): SeparationProgressCallback =
    SeparationProgressCallback { done, total ->
      try {
        if (!context.hasActiveReactInstance()) return@SeparationProgressCallback
        val payload = Arguments.createMap().apply {
          putString("operationId", operationId)
          putString("instanceId", instanceId)
          putInt("done", done)
          putInt("total", total)
        }
        context
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
          .emit("separationProgress", payload)
      } catch (_: Exception) {
        // JS bridge might already be shutting down.
      }
    }

  fun separateOfflineAudioBuffers(
    instanceId: String,
    audioInBufferId: String,
    audioOutBufferIds: ReadableArray,
    operationId: String?,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    val expectedStems = try {
      nativeGetSeparationNumStems(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    if (audioOutBufferIds.size() != expectedStems) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_STEM_COUNT_MISMATCH,
        "Expected $expectedStems output buffers, got ${audioOutBufferIds.size()}",
      )
      return
    }

    // Every stem id is present first (as on iOS), then one shared preflight: the input (kind,
    // existence, not empty), then every stem output (an empty in-memory offline buffer), the same
    // on both platforms.
    val audioOutIds = ArrayList<String>(audioOutBufferIds.size())
    for (i in 0 until audioOutBufferIds.size()) {
      val outId = audioOutBufferIds.getString(i)
      if (outId.isNullOrBlank()) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
          "Output buffer id missing at index $i",
        )
        return
      }
      audioOutIds.add(outId)
    }
    try {
      OfflineRun.preflight(OfflineRun.SEPARATION, audioInBufferId)
      for (outId in audioOutIds) {
        OfflineRun.preflight(OfflineRun.SEPARATION, "", audioOutBufferId = outId)
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    // Released between the preflight and here: the buffer is gone.
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
    if (audioInEntry == null) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioInBufferId",
      )
      return
    }
    val outputEntries = ArrayList<OfflineEntry.InMemory>(expectedStems)
    for (i in 0 until audioOutBufferIds.size()) {
      val outId = audioOutBufferIds.getString(i)!!
      val entry = PipelineAudioRegistry.getOffline(outId) as? OfflineEntry.InMemory
      if (entry == null) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
          "Offline audio buffer not found: $outId",
        )
        return
      }
      outputEntries.add(entry)
    }

    try {
      Log.i(
        SeparationErrorCodes.TAG,
        "separateOfflineAudioBuffers: instanceId=$instanceId audioIn=$audioInBufferId " +
          "numSamples=${audioInEntry.numSamples} sampleRate=${audioInEntry.sampleRate} " +
          "expectedStems=$expectedStems",
      )
      Log.i(
        SeparationErrorCodes.TAG,
        "separateOfflineAudioBuffers: bufferId=$audioInBufferId numSamples=${audioInEntry.numSamples}",
      )
      // The run holds a native lease on the engine from the buffer read to the stems; the model
      // rate the stems come back at is read under the same lease.
      val stemRate = IntArray(1)
      val stems = nativeProcessSeparationFromBuffer(
        instanceId,
        audioInBufferId,
        if (operationId.isNullOrEmpty()) null else makeOfflineProgressCallback(instanceId, operationId),
        stemRate,
      )
      if (stems == null || stems.size != expectedStems) {
        Log.e(
          SeparationErrorCodes.TAG,
          "separateOfflineAudioBuffers: native process invalid stems " +
            "expected=$expectedStems got=${stems?.size ?: -1}",
        )
        promise.reject(
          SeparationErrorCodes.SEPARATION_FAILED,
          "Failed to separate audio: native process returned invalid stems",
        )
        return
      }
      Log.i(
        SeparationErrorCodes.TAG,
        "separateOfflineAudioBuffers: native ok stemSizes=${stems.map { it.size }}",
      )
      // The stems come back at the model's output rate (the engine resamples the input), whatever
      // rate the caller created the empty output buffers with: label them with the model rate.
      val stemSampleRate = stemRate[0]
      for (i in 0 until expectedStems) {
        val stemSamples = stems[i]
        val outId = audioOutBufferIds.getString(i) ?: continue
        val audioOutEntry = outputEntries[i]
        if (!audioOutEntry.tryAdoptSamples(stemSamples, stemSampleRate)) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_OUTPUT_NOT_EMPTY,
            "Output buffer was populated concurrently: $outId",
          )
          return
        }
        PipelineAudioRegistry.refreshOffline(outId)
        PipelineAudioRegistry.upgradeToMmapIfNeeded(outId)
      }
      Log.i(
        SeparationErrorCodes.TAG,
        "separateOfflineAudioBuffers ok: instanceId=$instanceId",
      )
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      // The input buffer itself failed (missing, empty, file changed in place).
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(SeparationErrorCodes.TAG, "OOM Separation offline failed", e)
      promise.reject(
        SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY,
        OfflineOomError.message("separation"),
        e,
      )
    } catch (e: NativeOutOfMemoryException) {
      Log.e(SeparationErrorCodes.TAG, "OOM Separation offline failed (native): ${e.message}", e)
      promise.reject(
        SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY,
        OfflineOomError.message("separation", e.message),
        e,
      )
    } catch (e: Exception) {
      Log.e(SeparationErrorCodes.TAG, "separateOfflineAudioBuffers failed", e)
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(
        SeparationErrorCodes.SEPARATION_FAILED,
        "Failed to separate audio: ${e.message}",
        e,
      )
    }
  }

  fun getSampleRate(instanceId: String, promise: Promise) {
    try {
      promise.resolve(nativeGetSeparationSampleRate(instanceId))
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    }
  }

  fun getNumStems(instanceId: String, promise: Promise) {
    try {
      promise.resolve(nativeGetSeparationNumStems(instanceId))
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    }
  }

  fun destroySeparation(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(SeparationErrorCodes.SEPARATION_DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  fun startSeparationOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferIds: ReadableArray,
    options: ReadableMap,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startSeparationOfflineLivePipeline(reservation, instanceId, audioInLiveBufferId, audioOutLiveBufferIds, options, promise)
    }
  }

  private fun startSeparationOfflineLivePipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferIds: ReadableArray,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure.
      val expectedStems = nativeGetSeparationNumStems(instanceId)

      if (!audioInLiveBufferId.startsWith("live_")) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_KIND_MISMATCH,
          "Expected live audio buffer (live_*) for audioIn, got: $audioInLiveBufferId",
        )
        return
      }
      if (audioOutLiveBufferIds.size() != expectedStems) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_STEM_COUNT_MISMATCH,
          "Expected $expectedStems output buffers, got ${audioOutLiveBufferIds.size()}",
        )
        return
      }

      if (expectedStems > MAX_LIVE_STEMS) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT,
          "too many output stems: $expectedStems (at most $MAX_LIVE_STEMS)",
        )
        return
      }

      val audioOutIds = ArrayList<String>(expectedStems)
      for (i in 0 until audioOutLiveBufferIds.size()) {
        val outId = audioOutLiveBufferIds.getString(i)
        if (outId.isNullOrBlank()) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
            "Output buffer id missing at index $i",
          )
          return
        }
        if (!outId.startsWith("live_")) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_BUFFER_KIND_MISMATCH,
            "Expected live audio buffer (live_*) for audioOut, got: $outId",
          )
          return
        }
        audioOutIds.add(outId)
      }

      val attachedSegmentationEngineId = options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject(
          SEGMENTATION_REQUIRED,
          "$SEGMENTATION_REQUIRED: attachedSegmentationEngineId missing on native bridge",
        )
        return
      }

      val segmentLiveBufferId = options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isEmpty()) {
        promise.reject(SEGMENTATION_REQUIRED, "$SEGMENTATION_REQUIRED: segmentLiveBufferId missing on native bridge")
        return
      }

      // Audio in, the segment buffer the attached segmentation engine commits to, one audio out
      // per stem: one shared check, no cursor (the worker reads committed segments).
      val spec = separationStart(audioOutIds.size)
      val ids = arrayOf(audioInLiveBufferId, segmentLiveBufferId, *audioOutIds.toTypedArray())
      promise.withLiveStart(spec, ids) { lease ->
        val pipelineId = "live_offline_sep_${UUID.randomUUID()}"
        if (!livePipelines.replaceActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "SEPARATION_PIPELINE_ALREADY_RUNNING",
            "Separation pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val worker = SeparationOfflineLivePipelineWorker(
          pipelineId = pipelineId,
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          audioInputRef = OfflineLivePipelineWorker.AudioInput(
            liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
            audio = lease.liveAudioInput(0, audioInLiveBufferId),
          ),
          // One native lease per segment: a re-init or destroy of the instance stops this pipeline
          // first (the registry's quiesce step) and waits for the call that runs.
          processSeparation = { samples, sampleRate ->
            nativeProcessSeparation(instanceId, samples, sampleRate)
          },
          audioOutputEntries = audioOutIds.mapIndexed { i, outId ->
            PipelineAudioRegistry.liveHandle(outId, lease.sampleRate(2 + i))
          },
          stemSampleRate = nativeGetSeparationSampleRate(instanceId),
        )
        StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          livePipelines.clear(instanceId, pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            SeparationErrorCodes.SEPARATION_INSTANCE_NOT_FOUND,
            "Separation instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }
        promise.resolve(WritableNativeMap().apply { putString("pipelineId", pipelineId) })
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(SeparationErrorCodes.TAG, "OOM Separation live overload failed", e)
      promise.reject(
        SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY,
        OfflineOomError.message("separation"),
        e,
      )
    } catch (e: NativeOutOfMemoryException) {
      Log.e(SeparationErrorCodes.TAG, "OOM Separation live overload failed (native): ${e.message}", e)
      promise.reject(
        SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY,
        OfflineOomError.message("separation", e.message),
        e,
      )
    } catch (e: Exception) {
      promise.reject(SeparationErrorCodes.SEPARATION_FAILED, e.message ?: "live offline separation failed", e)
    }
  }

  private fun initResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    ProviderErrors.putExecutionProvider(map, result)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val mt = result["modelType"] as? String
    if (!mt.isNullOrBlank()) map.putString("modelType", mt)

    val models = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val detected = result["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
    for (entry in detected) {
      val m = Arguments.createMap()
      m.putString("type", entry["type"] ?: "")
      m.putString("modelDir", entry["modelDir"] ?: "")
      models.pushMap(m)
    }
    map.putArray("detectedModels", models)

    val sampleRate = result["sampleRate"] as? Int
    if (sampleRate != null && sampleRate > 0) {
      map.putInt("sampleRate", sampleRate)
    }
    val numStems = result["numStems"] as? Int
    if (numStems != null && numStems > 0) {
      map.putInt("numStems", numStems)
    }
    return map
  }

  private fun detectResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val mt = result["modelType"] as? String
    if (!mt.isNullOrBlank()) map.putString("modelType", mt)

    val models = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val detected = result["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
    for (entry in detected) {
      val m = Arguments.createMap()
      m.putString("type", entry["type"] ?: "")
      m.putString("modelDir", entry["modelDir"] ?: "")
      models.pushMap(m)
    }
    map.putArray("detectedModels", models)

    val languages = result["languages"] as? ArrayList<*>
    if (!languages.isNullOrEmpty()) {
      val arr = Arguments.createArray()
      for (entry in languages) {
        val value = entry as? String
        if (!value.isNullOrBlank()) arr.pushString(value)
      }
      if (arr.size() > 0) map.putArray("languages", arr)
    }

    val quantization = result["quantization"] as? String
    if (!quantization.isNullOrBlank()) map.putString("quantization", quantization)

    val detectionSources = result["detectionSources"] as? ArrayList<*>
    if (!detectionSources.isNullOrEmpty()) {
      val arr = Arguments.createArray()
      for (entry in detectionSources) {
        val value = entry as? String
        if (!value.isNullOrBlank()) arr.pushString(value)
      }
      if (arr.size() > 0) map.putArray("detectionSources", arr)
    }

    DetectPaths.putInto(map, result)

    return map
  }

  private companion object {
    const val SEGMENTATION_REQUIRED = "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED"

    /** The shared start check takes at most 16 buffers: the input audio, the segment buffer and the stems. */
    const val MAX_LIVE_STEMS = 14

    /** Live audio in, the live segment buffer, then [stems] live audio outs; in and outs recording. */
    fun separationStart(stems: Int): LiveStartSpec =
      LiveStartSpec(
        StartCodesId.Separation,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        // Every stem runs at the input's rate (the worker writes each segment at the input's rate).
        *Array(stems) {
          LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.OUT, LiveBufNeed.RECORDING, rateOf = 0)
        },
      )

    /**
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map. The native side resolves everything first (a failure
     * leaves the old engine untouched), then re-inits the id in the engine registry and runs
     * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine
     * to end. Returns success with the model facts, or `code` (the separation code row of the
     * shared C++) and `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    // Every call below holds a native lease on the engine for its duration and throws a coded
    // SEPARATION_INVALID_ARGUMENT / SEPARATION_INSTANCE_NOT_FOUND when the id has no usable engine.
    @JvmStatic
    private external fun nativeProcessSeparation(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): Array<FloatArray>?

    /** The whole offline run under one lease; `outSampleRate[0]` gets the rate of the returned stems. */
    @JvmStatic
    private external fun nativeProcessSeparationFromBuffer(
      instanceId: String,
      bufferId: String,
      progressCallback: SeparationProgressCallback?,
      outSampleRate: IntArray,
    ): Array<FloatArray>?

    @JvmStatic
    private external fun nativeGetSeparationSampleRate(instanceId: String): Int

    @JvmStatic
    private external fun nativeGetSeparationNumStems(instanceId: String): Int

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
