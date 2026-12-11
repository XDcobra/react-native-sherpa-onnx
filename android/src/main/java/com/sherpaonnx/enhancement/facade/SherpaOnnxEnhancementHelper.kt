package com.sherpaonnx.enhancement.facade

import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableNativeMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.detect.ModelPathValidationNative
import com.sherpaonnx.enhancement.config.EnhancementInitOptionsParser
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.enhancement.core.EnhancementErrorCodes
import com.sherpaonnx.enhancement.core.EnhancementInstance
import com.sherpaonnx.enhancement.core.EnhancementResultMapper
import com.sherpaonnx.enhancement.core.NativeEnhanceAudio
import com.sherpaonnx.enhancement.core.OnlineEnhancementInstance
import com.sherpaonnx.enhancement.pipeline.EnhancementOfflineLivePipelineWorker
import com.sherpaonnx.enhancement.pipeline.EnhancementPipelineWorker
import com.sherpaonnx.lifecycle.ActivePipelineStop
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

internal class SherpaOnnxEnhancementHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectEnhancementModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?,
) {
  private val instances = ConcurrentHashMap<String, EnhancementInstance>()
  private val onlineInstances = ConcurrentHashMap<String, OnlineEnhancementInstance>()
  private val activeLivePipelineByInstance = ConcurrentHashMap<String, String>()
  private val activeOnlinePipelineByInstance = ConcurrentHashMap<String, String>()

  /**
   * Stops the live pipeline of the instance and waits for it. False when it still runs after the
   * wait: a start that replaces it is rejected, never run next to it on the same engine.
   */
  private fun stopActiveLivePipeline(instanceId: String): Boolean =
    ActivePipelineStop.stopForReplace(
      instanceId = instanceId,
      activeByInstance = activeLivePipelineByInstance,
    )

  private fun stopActiveOnlinePipeline(instanceId: String) {
    ActivePipelineStop.stopForInstance(
      instanceId = instanceId,
      activeByInstance = activeOnlinePipelineByInstance,
      removeFromRegistry = true,
    )
  }

  fun shutdown() {
    for (id in activeLivePipelineByInstance.keys.toList()) {
      stopActiveLivePipeline(id)
    }
    for (id in activeOnlinePipelineByInstance.keys.toList()) {
      stopActiveOnlinePipeline(id)
    }
    for (inst in instances.values.toList()) {
      NativeInstanceGate.releaseWhenIdle(inst.gateKey()) {
        try {
          nativeUnloadOffline(inst.instanceId)
        } catch (_: Exception) {
        }
      }
    }
    instances.clear()
    for (inst in onlineInstances.values.toList()) {
      NativeInstanceGate.releaseWhenIdle(inst.gateKey()) {
        try {
          nativeUnloadOnline(inst.instanceId)
        } catch (_: Exception) {
        }
      }
    }
    onlineInstances.clear()
    nativeShutdownAll()
  }

  fun detectEnhancementModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    try {
      val result = nativeDetectEnhancementModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        promise.reject(EnhancementErrorCodes.ENHANCEMENT_DETECT_FAILED, "Enhancement model detection returned null")
        return
      }
      promise.resolve(EnhancementResultMapper.detectResultToWritable(result))
    } catch (e: Exception) {
      Log.e(EnhancementErrorCodes.TAG, "Enhancement detection failed", e)
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_DETECT_FAILED,
        "Enhancement model detection failed: ${e.message}",
        e,
      )
    }
  }

  fun initializeEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val parsed = EnhancementInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        }
      )
      return
    }
    try {
      if (parsed.initMode == "custom") {
        initializeEnhancementCustom(instanceId, parsed, promise)
      } else {
        initializeEnhancementAuto(instanceId, parsed, promise)
      }
    } catch (e: Exception) {
      Log.e(EnhancementErrorCodes.TAG, "Failed to initialize enhancement", e)
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Failed to initialize enhancement: ${e.message}",
        e,
      )
    }
  }

  private fun initializeEnhancementCustom(
    instanceId: String,
    parsed: EnhancementInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelTypeStr = parsed.modelType.trim()
    if (modelTypeStr.isEmpty() || modelTypeStr == "auto") {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "custom init requires a concrete modelType",
      )
      return
    }
    if (modelTypeStr != "gtcrn" && modelTypeStr != "dpdfnet" && modelTypeStr != "voxlock") {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Unsupported enhancement model type: $modelTypeStr",
      )
      return
    }

    val pathStrings = parsed.modelPaths.orEmpty()
    ModelPathValidationNative.validate("enhancement", modelTypeStr, pathStrings)?.let { errorMsg ->
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, errorMsg)
      return
    }

    val result = nativeInitializeOfflineCustom(
      instanceId,
      modelTypeStr,
      HashMap(pathStrings),
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveOfflineInit(instanceId, result, promise)
  }

  private fun initializeEnhancementAuto(
    instanceId: String,
    parsed: EnhancementInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelDir = parsed.modelDir.orEmpty()
    if (modelDir.isBlank()) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, "modelDir is required for initMode auto")
      return
    }
    val result = nativeInitializeOfflineAuto(
      instanceId,
      modelDir,
      parsed.modelType,
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveOfflineInit(instanceId, result, promise)
  }

  private fun resolveOfflineInit(
    instanceId: String,
    result: HashMap<String, Any>?,
    promise: Promise,
  ) {
    if (result == null) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, "Enhancement initialize returned null")
      return
    }
    if (result["success"] as? Boolean != true) {
      val error = (result["error"] as? String)?.takeIf { it.isNotBlank() }
        ?: "Failed to initialize enhancement"
      if (NativeFailures.isOutOfMemory(result)) {
        ProviderErrors.rejectOutOfMemory(
          promise,
          result,
          EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY,
          OfflineOomError.initMessage("enhancement", error),
        )
        return
      }
      ProviderErrors.rejectInit(promise, result, EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, error)
      return
    }
    instances[instanceId] = EnhancementInstance(instanceId)
    val out = Arguments.createMap()
    out.putBoolean("success", true)
    ProviderErrors.putExecutionProvider(out, result)
    out.putArray(
      "detectedModels",
      EnhancementResultMapper.detectedModelsToWritableArray(
        result["detectedModels"] as? ArrayList<*>
      ),
    )
    out.putString("modelType", (result["modelType"] as? String) ?: "unknown")
    out.putInt("sampleRate", (result["sampleRate"] as? Number)?.toInt() ?: 0)
    promise.resolve(out)
  }

  fun enhanceOfflineAudioBuffers(
    instanceId: String,
    audioInBufferId: String,
    audioOutBufferId: String,
    promise: Promise,
  ) {
    val inst = instances[instanceId]
    if (inst == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
        "Enhancement instance not found: $instanceId",
      )
      return
    }

    if (!audioInBufferId.startsWith("off_")) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) for audioIn, got: $audioInBufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
    if (audioInEntry == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioInBufferId",
      )
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_EMPTY,
        "Input offline audio buffer is empty: $audioInBufferId",
      )
      return
    }

    if (!audioOutBufferId.startsWith("off_")) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) for audioOut, got: $audioOutBufferId",
      )
      return
    }
    val audioOutEntry = PipelineAudioRegistry.getOffline(audioOutBufferId)
    if (audioOutEntry == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioOutBufferId",
      )
      return
    }

    if (audioOutEntry !is OfflineEntry.InMemory) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_OUTPUT_NOT_EMPTY,
        "Output buffer must be an in-memory offline buffer: $audioOutBufferId",
      )
      return
    }
    if (audioOutEntry.numSamples != 0) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_OUTPUT_NOT_EMPTY,
        "Output offline audio buffer must be empty: $audioOutBufferId",
      )
      return
    }

    try {
      val gateKey = inst.gateKey()
      if (!NativeInstanceGate.beginUse(gateKey)) {
        promise.reject(
          EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
          "Enhancement instance released: $instanceId",
        )
        return
      }
      val audio = try {
        runOfflineFromBuffer(instanceId, audioInBufferId)
      } finally {
        NativeInstanceGate.endUse(gateKey)
      }
      // The denoiser returns audio at its model rate; label the output buffer with that rate.
      if (!audioOutEntry.tryAdoptSamples(audio.samples, audio.sampleRate)) {
        promise.reject(
          EnhancementErrorCodes.ENHANCEMENT_OUTPUT_NOT_EMPTY,
          "Output buffer was populated concurrently: $audioOutBufferId",
        )
        return
      }
      PipelineAudioRegistry.refreshOffline(audioOutBufferId)
      PipelineAudioRegistry.upgradeToMmapIfNeeded(audioOutBufferId)
      promise.resolve(null)
    } catch (e: OutOfMemoryError) {
      Log.e(EnhancementErrorCodes.TAG, "OOM Enhancement offline failed", e)
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY,
        OfflineOomError.message("enhancement"),
        e
      )
    } catch (e: NativeOutOfMemoryException) {
      Log.e(EnhancementErrorCodes.TAG, "OOM Enhancement offline failed (native): ${e.message}", e)
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY,
        OfflineOomError.message("enhancement", e.message),
        e
      )
    } catch (e: Exception) {
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_FAILED,
        "Failed to enhance audio: ${e.message}",
        e,
      )
    }
  }

  fun setVoiceSample(
    instanceId: String,
    bufferId: String,
    promise: Promise,
  ) {
    val offlineInst = instances[instanceId]
    val onlineInst = onlineInstances[instanceId]
    if (offlineInst == null && onlineInst == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
        "Enhancement instance not found: $instanceId",
      )
      return
    }

    if (!bufferId.startsWith("off_")) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) for voice sample, got: $bufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(bufferId)
    if (audioInEntry == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $bufferId",
      )
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_EMPTY,
        "Input offline audio buffer is empty: $bufferId",
      )
      return
    }

    try {
      val gateKey = offlineInst?.gateKey() ?: onlineInst!!.gateKey()
      if (!NativeInstanceGate.beginUse(gateKey)) {
        promise.reject(
          EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
          "Enhancement instance released: $instanceId",
        )
        return
      }
      val result = try {
        nativeSetVoiceSampleFromBuffer(instanceId, bufferId)
      } finally {
        NativeInstanceGate.endUse(gateKey)
      }
      if (result == null || result["success"] as? Boolean != true) {
        val error = (result?.get("error") as? String)?.takeIf { it.isNotBlank() }
          ?: "Failed to set VoxLock voice sample"
        if (NativeFailures.isOutOfMemory(result)) {
          promise.reject(
            EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY,
            OfflineOomError.message("enhancement", error),
          )
          return
        }
        // The online engine failed under a provider other than cpu: ENHANCEMENT_PROVIDER_FAILED.
        try {
          ProviderErrors.throwIfProviderFailure(result)
        } catch (e: ProviderErrors.ProviderFailedException) {
          ProviderErrors.rejectIfProviderFailure(promise, e)
          return
        }
        // Any other engine failure is ENHANCEMENT_FAILED; a rejected sample is INVALID_ARGUMENT.
        promise.reject(
          if (result?.get("engineFailed") == true) {
            EnhancementErrorCodes.ENHANCEMENT_FAILED
          } else {
            EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT
          },
          error,
        )
        return
      }
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_FAILED,
        "Failed to set VoxLock voice sample: ${e.message}",
        e,
      )
    }
  }

  fun getSampleRate(instanceId: String, promise: Promise) {
    if (instances[instanceId] == null && onlineInstances[instanceId] == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
        "Enhancement instance not found: $instanceId",
      )
      return
    }
    val sampleRate = nativeGetSampleRate(instanceId)
    if (sampleRate <= 0) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT,
        "Enhancement instance not found: $instanceId",
      )
      return
    }
    promise.resolve(sampleRate)
  }

  fun destroyEnhancement(instanceId: String, promise: Promise) {
    stopActiveLivePipeline(instanceId)
    val inst = instances.remove(instanceId)
    if (inst != null) {
      NativeInstanceGate.releaseWhenIdle(inst.gateKey()) {
        try {
          nativeUnloadOffline(instanceId)
        } catch (_: Exception) {
        }
      }
    }
    promise.resolve(null)
  }

  fun initializeStreamingEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, "instanceId is required")
      return
    }
    val parsed = EnhancementInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        }
      )
      return
    }
    try {
      if (parsed.initMode == "custom") {
        initializeOnlineEnhancementCustom(instanceId, parsed, promise)
      } else {
        initializeOnlineEnhancementAuto(instanceId, parsed, promise)
      }
    } catch (e: Exception) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Failed to initialize online enhancement: ${e.message}",
        e,
      )
    }
  }

  private fun initializeOnlineEnhancementCustom(
    instanceId: String,
    parsed: EnhancementInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelTypeStr = parsed.modelType.trim()
    if (modelTypeStr.isEmpty() || modelTypeStr == "auto") {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "custom init requires a concrete modelType",
      )
      return
    }
    if (modelTypeStr != "gtcrn" && modelTypeStr != "dpdfnet" && modelTypeStr != "voxlock") {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Unsupported enhancement model type: $modelTypeStr",
      )
      return
    }

    val pathStrings = parsed.modelPaths.orEmpty()
    ModelPathValidationNative.validate("enhancement", modelTypeStr, pathStrings)?.let { errorMsg ->
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, errorMsg)
      return
    }

    val result = nativeInitializeOnlineCustom(
      instanceId,
      modelTypeStr,
      HashMap(pathStrings),
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveOnlineInit(instanceId, result, promise)
  }

  private fun initializeOnlineEnhancementAuto(
    instanceId: String,
    parsed: EnhancementInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelDir = parsed.modelDir.orEmpty()
    if (modelDir.isBlank()) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "modelDir is required for initMode auto",
      )
      return
    }
    val result = nativeInitializeOnlineAuto(
      instanceId,
      modelDir,
      parsed.modelType,
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveOnlineInit(instanceId, result, promise)
  }

  private fun resolveOnlineInit(
    instanceId: String,
    result: HashMap<String, Any>?,
    promise: Promise,
  ) {
    if (result == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Online enhancement initialize returned null",
      )
      return
    }
    if (result["success"] as? Boolean != true) {
      val error = (result["error"] as? String)?.takeIf { it.isNotBlank() }
        ?: "Failed to initialize online enhancement"
      if (NativeFailures.isOutOfMemory(result)) {
        ProviderErrors.rejectOutOfMemory(
          promise,
          result,
          EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY,
          OfflineOomError.initMessage("enhancement", error),
        )
        return
      }
      ProviderErrors.rejectInit(promise, result, EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, error)
      return
    }
    onlineInstances[instanceId] = OnlineEnhancementInstance(instanceId)
    val out = Arguments.createMap()
    out.putBoolean("success", true)
    ProviderErrors.putExecutionProvider(out, result)
    out.putString("modelType", (result["modelType"] as? String) ?: "unknown")
    out.putInt("sampleRate", (result["sampleRate"] as? Number)?.toInt() ?: 0)
    out.putInt("frameShiftInSamples", (result["frameShiftInSamples"] as? Number)?.toInt() ?: 0)
    promise.resolve(out)
  }

  fun startEnhancementPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    promise: Promise,
  ) {
    if (onlineInstances[instanceId] == null) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_FAILED,
        "Online enhancement instance not found: $instanceId",
      )
      return
    }

    // A rate of 0 means the native instance is gone; 0 must not turn into "any rate" below.
    val denoiserSampleRate = nativeGetSampleRate(instanceId).coerceAtLeast(0)
    if (denoiserSampleRate == 0) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_FAILED,
        "Online enhancement instance not found: $instanceId",
      )
      return
    }
    promise.withLiveStart(
      ENHANCEMENT_ONLINE_START,
      arrayOf(audioInLiveBufferId, audioOutLiveBufferId),
      intArrayOf(denoiserSampleRate, 0),
    ) { lease ->
      try {
        // Busy, after the buffers: the shared replace path (stop -> wait -> drop); an old pipeline
        // that still runs after the wait keeps the engine and the new start is refused.
        if (!ActivePipelineStop.stopForReplace(instanceId, activeOnlinePipelineByInstance)) {
          promise.reject(
            PIPELINE_ALREADY_RUNNING,
            "Enhancement pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val worker = EnhancementPipelineWorker(
          instanceId,
          PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
          lease.liveAudioInput(0, audioInLiveBufferId),
          PipelineAudioRegistry.liveHandle(audioOutLiveBufferId, lease.sampleRate(1)),
        )
        val pipelineId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          activeOnlinePipelineByInstance.remove(instanceId, completion.pipelineId)
          emitPipelineCompletedEvent(completion)
        }
        activeOnlinePipelineByInstance[instanceId] = pipelineId

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      } catch (e: Exception) {
        promise.reject(
          EnhancementErrorCodes.PIPELINE_FAILED,
          "Failed to start enhancement pipeline: ${e.message}",
          e,
        )
      }
    }
  }

  fun unloadOnline(instanceId: String, promise: Promise) {
    stopActiveOnlinePipeline(instanceId)
    val inst = onlineInstances.remove(instanceId)
    if (inst != null) {
      NativeInstanceGate.releaseWhenIdle(inst.gateKey()) {
        try {
          nativeUnloadOnline(instanceId)
        } catch (_: Exception) {
        }
      }
    }
    promise.resolve(null)
  }

  fun startEnhancementOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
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
      if (instances[instanceId] == null) {
        promise.reject(EnhancementErrorCodes.ENHANCEMENT_INVALID_ARGUMENT, "Enhancement instance not found: $instanceId")
        return
      }
      promise.withLiveStart(
        ENHANCEMENT_OFFLINE_LIVE_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, audioOutLiveBufferId),
      ) { lease ->
        val pipelineId = "live_offline_enh_${UUID.randomUUID()}"
        if (!stopActiveLivePipeline(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            PIPELINE_ALREADY_RUNNING,
            "Enhancement pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val worker = EnhancementOfflineLivePipelineWorker(
          pipelineId = pipelineId,
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          audioInputRef = OfflineLivePipelineWorker.AudioInput(
            liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
            audio = lease.liveAudioInput(0, audioInLiveBufferId),
          ),
          instanceId = instanceId,
          audioOutputEntry = PipelineAudioRegistry.liveHandle(audioOutLiveBufferId, lease.sampleRate(2)),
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
    } catch (e: Exception) {
      promise.reject(EnhancementErrorCodes.PIPELINE_FAILED, e.message ?: "live offline enhancement failed", e)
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

  companion object {
    private const val SEGMENTATION_REQUIRED = "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED"
    private const val PIPELINE_ALREADY_RUNNING = "ENHANCEMENT_PIPELINE_ALREADY_RUNNING"

    /**
     * Live audio in, the live segment buffer the attached segmentation engine commits to, and
     * live audio out. No cursor: the worker reads committed segments.
     */
    private val ENHANCEMENT_OFFLINE_LIVE_START =
      LiveStartSpec(
        StartCodesId.Enhancement,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        // The output runs at the input's rate (the worker writes each segment at the input's rate).
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.OUT, LiveBufNeed.RECORDING, rateOf = 0),
      )

    /** Live audio in (cursor, denoiser rate) and live audio out, both recording. */
    private val ENHANCEMENT_ONLINE_START =
      LiveStartSpec(
        StartCodesId.Enhancement,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )

    private fun parseAudio(result: HashMap<String, Any>?): NativeEnhanceAudio {
      if (result == null || result["success"] as? Boolean != true) {
        ProviderErrors.throwIfProviderFailure(result)
        val error = (result?.get("error") as? String)?.takeIf { it.isNotBlank() }
          ?: "Enhancement run failed"
        NativeFailures.throwIfOutOfMemory(result, error)
        throw IllegalStateException(error)
      }
      val samples = result["samples"] as? FloatArray ?: FloatArray(0)
      val sampleRate = (result["sampleRate"] as? Number)?.toInt() ?: 0
      return NativeEnhanceAudio(samples, sampleRate)
    }

    fun runOffline(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): NativeEnhanceAudio = parseAudio(nativeOfflineRun(instanceId, samples, sampleRate))

    fun runOfflineFromBuffer(
      instanceId: String,
      bufferId: String,
    ): NativeEnhanceAudio = parseAudio(nativeOfflineRunFromBuffer(instanceId, bufferId))

    fun runOnline(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): NativeEnhanceAudio = parseAudio(nativeOnlineRun(instanceId, samples, sampleRate))

    fun flushOnline(instanceId: String): NativeEnhanceAudio =
      parseAudio(nativeOnlineFlush(instanceId))

    fun resetOnline(instanceId: String) {
      nativeOnlineReset(instanceId)
    }

    fun sampleRate(instanceId: String): Int = nativeGetSampleRate(instanceId)

    fun frameShift(instanceId: String): Int = nativeGetFrameShift(instanceId)

    @JvmStatic
    private external fun nativeInitializeOfflineAuto(
      instanceId: String,
      modelDir: String,
      modelType: String,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeOfflineCustom(
      instanceId: String,
      modelType: String,
      modelPaths: HashMap<String, String>,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeOnlineAuto(
      instanceId: String,
      modelDir: String,
      modelType: String,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeOnlineCustom(
      instanceId: String,
      modelType: String,
      modelPaths: HashMap<String, String>,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeSetVoiceSample(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeSetVoiceSampleFromBuffer(
      instanceId: String,
      bufferId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeOfflineRun(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeOfflineRunFromBuffer(
      instanceId: String,
      bufferId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeOnlineRun(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeOnlineFlush(instanceId: String): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeOnlineReset(instanceId: String)

    @JvmStatic
    private external fun nativeGetSampleRate(instanceId: String): Int

    @JvmStatic
    private external fun nativeGetFrameShift(instanceId: String): Int

    @JvmStatic
    private external fun nativeUnloadOffline(instanceId: String)

    @JvmStatic
    private external fun nativeUnloadOnline(instanceId: String)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
