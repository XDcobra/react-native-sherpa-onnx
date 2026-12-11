package com.sherpaonnx.separation.facade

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
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.lifecycle.ActivePipelineStop
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.separation.config.SeparationInitOptionsParser
import com.sherpaonnx.separation.core.SeparationErrorCodes
import com.sherpaonnx.separation.core.SeparationProgressCallback
import com.sherpaonnx.separation.pipeline.SeparationOfflineLivePipelineWorker
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

internal class SherpaOnnxSeparationHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectSeparationModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?,
) {
  private val activeLivePipelineByInstance = ConcurrentHashMap<String, String>()
  private val activeInstanceIds = ConcurrentHashMap.newKeySet<String>()

  private fun separationGateKey(instanceId: String): String = "sep:$instanceId"

  /**
   * Stops the live pipeline of the instance and waits for it. False when it still runs after the
   * wait: a start that replaces it is rejected, never run next to it on the same engine.
   */
  private fun stopActiveLivePipeline(instanceId: String): Boolean =
    ActivePipelineStop.stopForReplace(
      instanceId = instanceId,
      activeByInstance = activeLivePipelineByInstance,
    )

  private fun processSeparationGated(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): Array<FloatArray>? {
    val gateKey = separationGateKey(instanceId)
    if (!NativeInstanceGate.beginUse(gateKey)) return null
    return try {
      nativeProcessSeparation(instanceId, samples, sampleRate)
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
  }

  private fun processSeparationFromBufferGated(
    instanceId: String,
    bufferId: String,
    progressCallback: SeparationProgressCallback?,
  ): Array<FloatArray>? {
    val gateKey = separationGateKey(instanceId)
    if (!NativeInstanceGate.beginUse(gateKey)) return null
    return try {
      nativeProcessSeparationFromBuffer(instanceId, bufferId, progressCallback)
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
  }

  fun shutdown() {
    for (id in activeLivePipelineByInstance.keys.toList()) {
      stopActiveLivePipeline(id)
    }
    val ids = activeInstanceIds.toList()
    activeInstanceIds.clear()
    for (id in ids) {
      NativeInstanceGate.releaseWhenIdle(separationGateKey(id)) {
        try {
          nativeReleaseSeparation(id)
        } catch (_: Exception) {
        }
      }
    }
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

  fun initializeSeparation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val parsed = SeparationInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        },
      )
      return
    }
    try {
      val numThreads = parsed.numThreads.toInt().coerceAtLeast(1)
      val result = if (parsed.initMode == "custom") {
        val modelTypeStr = parsed.modelType.trim()
        if (modelTypeStr.isEmpty() || modelTypeStr == "auto") {
          promise.reject(
            SeparationErrorCodes.SEPARATION_INIT_FAILED,
            "modelType is required for initMode custom",
          )
          return
        }
        val paths = parsed.modelPaths
        if (paths.isNullOrEmpty()) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_INIT_FAILED,
            "modelPaths is required for initMode custom",
          )
          return
        }
        nativeInitializeSeparationCustom(
          instanceId,
          modelTypeStr,
          pathsToHashMap(paths),
          numThreads,
          parsed.provider,
          parsed.debug,
        )
      } else {
        val modelDir = parsed.modelDir
        if (modelDir.isNullOrBlank()) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_INIT_FAILED,
            "modelDir is required for initMode auto",
          )
          return
        }
        nativeInitializeSeparationAuto(
          instanceId,
          modelDir,
          parsed.modelType,
          numThreads,
          parsed.provider,
          parsed.debug,
        )
      }
      if (result == null) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_INIT_FAILED,
          "Separation initialization returned null",
        )
        return
      }
      val success = result["success"] as? Boolean ?: false
      if (!success) {
        val error = result["error"] as? String
        Log.e(
          SeparationErrorCodes.TAG,
          "initializeSeparation failed: instanceId=$instanceId error=$error",
        )
        val message = error?.takeIf { it.isNotBlank() } ?: "Failed to initialize separation"
        if (NativeFailures.isOutOfMemory(result)) {
          promise.reject(
            SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY,
            OfflineOomError.initMessage("separation", message),
          )
          return
        }
        ProviderErrors.rejectInit(promise, result, SeparationErrorCodes.SEPARATION_INIT_FAILED, message)
        return
      }
      val sampleRate = result["sampleRate"] as? Int ?: 0
      val numStems = result["numStems"] as? Int ?: 0
      Log.i(
        SeparationErrorCodes.TAG,
        "initializeSeparation ok: instanceId=$instanceId sampleRate=$sampleRate numStems=$numStems",
      )
      activeInstanceIds.add(instanceId)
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
    if (instanceId.isBlank()) {
      promise.reject(SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT, "instanceId is required")
      return
    }

    if (!audioInBufferId.startsWith("off_")) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) for audioIn, got: $audioInBufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
    if (audioInEntry == null) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioInBufferId",
      )
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_BUFFER_EMPTY,
        "Input offline audio buffer is empty: $audioInBufferId",
      )
      return
    }

    val expectedStems = nativeGetSeparationNumStems(instanceId)
    if (expectedStems <= 0) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT,
        "Separation instance not found: $instanceId",
      )
      return
    }
    if (audioOutBufferIds.size() != expectedStems) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_STEM_COUNT_MISMATCH,
        "Expected $expectedStems output buffers, got ${audioOutBufferIds.size()}",
      )
      return
    }

    val outputEntries = ArrayList<OfflineEntry.InMemory>(expectedStems)
    for (i in 0 until audioOutBufferIds.size()) {
      val outId = audioOutBufferIds.getString(i)
      if (outId.isNullOrBlank()) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
          "Output buffer id missing at index $i",
        )
        return
      }
      if (!outId.startsWith("off_")) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_KIND_MISMATCH,
          "Expected offline audio buffer (off_*) for audioOut, got: $outId",
        )
        return
      }
      val audioOutEntry = PipelineAudioRegistry.getOffline(outId)
      if (audioOutEntry == null) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_BUFFER_NOT_FOUND,
          "Offline audio buffer not found: $outId",
        )
        return
      }
      if (audioOutEntry !is OfflineEntry.InMemory) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_OUTPUT_NOT_EMPTY,
          "Output buffer must be an in-memory offline buffer: $outId",
        )
        return
      }
      if (audioOutEntry.numSamples != 0) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_OUTPUT_NOT_EMPTY,
          "Output offline audio buffer must be empty: $outId",
        )
        return
      }
      outputEntries.add(audioOutEntry)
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
      val stems = processSeparationFromBufferGated(
        instanceId,
        audioInBufferId,
        if (operationId.isNullOrEmpty()) null else makeOfflineProgressCallback(instanceId, operationId),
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
      val stemSampleRate = nativeGetSeparationSampleRate(instanceId)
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
    if (instanceId.isBlank()) {
      promise.reject(SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val sampleRate = nativeGetSeparationSampleRate(instanceId)
    if (sampleRate <= 0) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT,
        "Separation instance not found: $instanceId",
      )
      return
    }
    promise.resolve(sampleRate)
  }

  fun getNumStems(instanceId: String, promise: Promise) {
    if (instanceId.isBlank()) {
      promise.reject(SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val numStems = nativeGetSeparationNumStems(instanceId)
    if (numStems <= 0) {
      promise.reject(
        SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT,
        "Separation instance not found: $instanceId",
      )
      return
    }
    promise.resolve(numStems)
  }

  fun destroySeparation(instanceId: String, promise: Promise) {
    if (instanceId.isBlank()) {
      promise.reject(SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT, "instanceId is required")
      return
    }
    stopActiveLivePipeline(instanceId)
    activeInstanceIds.remove(instanceId)
    NativeInstanceGate.releaseWhenIdle(separationGateKey(instanceId)) {
      nativeReleaseSeparation(instanceId)
    }
    promise.resolve(null)
  }

  fun startSeparationOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferIds: ReadableArray,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      val expectedStems = nativeGetSeparationNumStems(instanceId)
      if (expectedStems <= 0) {
        promise.reject(
          SeparationErrorCodes.SEPARATION_INVALID_ARGUMENT,
          "Separation instance not found: $instanceId",
        )
        return
      }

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
        if (!stopActiveLivePipeline(instanceId)) {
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
          processSeparation = { samples, sampleRate ->
            processSeparationGated(instanceId, samples, sampleRate)
          },
          audioOutputEntries = audioOutIds.mapIndexed { i, outId ->
            PipelineAudioRegistry.liveHandle(outId, lease.sampleRate(2 + i))
          },
          stemSampleRate = nativeGetSeparationSampleRate(instanceId),
        )
        activeLivePipelineByInstance[instanceId] = pipelineId
        try {
          StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
            activeLivePipelineByInstance.remove(instanceId, pipelineId)
            emitPipelineCompletedEvent(completion)
          }
        } catch (e: Throwable) {
          // A worker that did not start leaves no active pipeline behind for the instance.
          activeLivePipelineByInstance.remove(instanceId, pipelineId)
          throw e
        }
        promise.resolve(WritableNativeMap().apply { putString("pipelineId", pipelineId) })
      }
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

  private fun emitPipelineCompletedEvent(completion: StreamingPipelineCompletion) {
    try {
      val payload = Arguments.createMap().apply {
        putString("pipelineId", completion.pipelineId)
        putString("reason", completion.reason)
        putDouble("chunksProcessed", completion.chunksProcessed.toDouble())
        putDouble("unitsRead", completion.unitsRead.toDouble())
        putDouble("unitsWritten", completion.unitsWritten.toDouble())
        if (completion.error != null) {
          putString("error", completion.error)
        } else {
          putNull("error")
        }
        if (completion.errorCode != null) {
          putString("errorCode", completion.errorCode)
        } else {
          putNull("errorCode")
        }
      }

      context
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("streamingPipelineCompleted", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }

  private fun pathsToHashMap(paths: Map<String, String>): HashMap<String, String> {
    val map = HashMap<String, String>(paths.size)
    for ((key, value) in paths) {
      map[key] = value
    }
    return map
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

    @Suppress("UNCHECKED_CAST")
    val paths = result["paths"] as? HashMap<String, Any?>
    if (paths != null) {
      val writablePaths = Arguments.createMap()
      val vocals = paths["vocals"] as? String
      if (!vocals.isNullOrBlank()) writablePaths.putString("vocals", vocals)
      val accompaniment = paths["accompaniment"] as? String
      if (!accompaniment.isNullOrBlank()) {
        writablePaths.putString("accompaniment", accompaniment)
      }
      val modelPath = paths["model"] as? String
      if (!modelPath.isNullOrBlank()) writablePaths.putString("model", modelPath)
      if (writablePaths.toHashMap().isNotEmpty()) {
        map.putMap("paths", writablePaths)
      }
    }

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

    @JvmStatic
    private external fun nativeInitializeSeparationAuto(
      instanceId: String,
      modelDir: String,
      modelType: String,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeSeparationCustom(
      instanceId: String,
      modelType: String,
      modelPaths: HashMap<String, String>,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeProcessSeparation(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): Array<FloatArray>?

    @JvmStatic
    private external fun nativeProcessSeparationFromBuffer(
      instanceId: String,
      bufferId: String,
      progressCallback: SeparationProgressCallback?,
    ): Array<FloatArray>?

    @JvmStatic
    private external fun nativeGetSeparationSampleRate(instanceId: String): Int

    @JvmStatic
    private external fun nativeGetSeparationNumStems(instanceId: String): Int

    @JvmStatic
    private external fun nativeReleaseSeparation(instanceId: String)
  }
}
