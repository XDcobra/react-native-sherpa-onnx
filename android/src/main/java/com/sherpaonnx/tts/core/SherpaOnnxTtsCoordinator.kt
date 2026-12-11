package com.sherpaonnx.tts.core

import android.os.Handler
import android.os.Looper
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import com.sherpaonnx.tts.pipeline.TtsOfflineLivePipelineWorker
import com.sherpaonnx.tts.pipeline.TtsVoiceCloneConfig
import com.sherpaonnx.tts.config.TtsGenerationOptionsParser
import com.sherpaonnx.tts.service.TtsBatchGenerationService
import com.sherpaonnx.tts.service.TtsInitializationService
import com.sherpaonnx.tts.service.TtsLifecycleService
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors

/** Thin coordinator that wires TTS services behind module-facing facades. */
internal class SherpaOnnxTtsCoordinator(
  context: ReactApplicationContext,
  detectTtsModel: (modelDir: String, assetName: String?, modelType: String?, quantization: String?) -> HashMap<String, Any>?,
) {
  private val reactContext = context
  private val repository = TtsEngineRepository()
  private val mainHandler = Handler(Looper.getMainLooper())

  private val initializationService = TtsInitializationService(
    context,
    repository,
    detectTtsModel,
    mainHandler,
  )

  private val ttsSynthesisExecutor = Executors.newSingleThreadExecutor { runnable ->
    Thread(runnable, "SherpaOnnx-tts-synthesis")
  }

  private val batchGenerationService =
    TtsBatchGenerationService(repository, reactContext, ttsSynthesisExecutor)

  private val lifecycleService = TtsLifecycleService(
    repository,
    detectTtsModel
  )

  fun shutdown() {
    // Queued syntheses are dropped; a running one finishes before its engine is released.
    ttsSynthesisExecutor.shutdownNow()
    lifecycleService.shutdown()
  }

  fun initializeTts(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) = initializationService.initializeTts(instanceId, options, promise)

  fun updateTtsParams(
    instanceId: String,
    noiseScale: Double?,
    noiseScaleW: Double?,
    lengthScale: Double?,
    promise: Promise
  ) = initializationService.updateTtsParams(instanceId, noiseScale, noiseScaleW, lengthScale, promise)

  fun synthesizeTts(instanceId: String, textInBufferId: String, audioOutBufferId: String, options: ReadableMap?, promise: Promise) =
    batchGenerationService.synthesizeTts(instanceId, textInBufferId, audioOutBufferId, options, promise)

  fun cancelTtsSynthesis(operationId: String, promise: Promise) =
    batchGenerationService.cancelTtsSynthesis(operationId, promise)

  fun getTtsSampleRate(instanceId: String, promise: Promise) =
    lifecycleService.getTtsSampleRate(instanceId, promise)

  fun getTtsNumSpeakers(instanceId: String, promise: Promise) =
    lifecycleService.getTtsNumSpeakers(instanceId, promise)

  fun destroyTts(instanceId: String, promise: Promise) =
    lifecycleService.destroyTts(instanceId, promise)

  fun detectTtsModel(modelDir: String, assetName: String?, modelType: String?, quantization: String?, promise: Promise) =
    lifecycleService.detectTtsModel(modelDir, assetName, modelType, quantization, promise)

  // Instance → active pipeline tracking (one pipeline per engine instance)
  private val instanceToPipeline = ConcurrentHashMap<String, String>()

  fun startTtsOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    try {
      val attachedSegmentationEngineId =
        options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: attachedSegmentationEngineId is required",
        )
        return
      }
      val segmentLiveBufferId = options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: segmentLiveBufferId is required",
        )
        return
      }

      val inst = repository.get(instanceId)
      if (inst == null || !inst.hasEngine()) {
        promise.reject("TTS_PIPELINE_INSTANCE_NOT_FOUND", "TTS engine instance not found: $instanceId")
        return
      }

      // A rate of 0 never means "any rate": an engine without one is gone.
      val ttsSampleRate = inst.dispatchSampleRate()
      if (ttsSampleRate <= 0) {
        promise.reject("TTS_PIPELINE_INSTANCE_NOT_FOUND", "TTS engine instance not found: $instanceId")
        return
      }

      promise.withLiveStart(
        TTS_LIVE_START,
        arrayOf(textInLiveBufferId, segmentLiveBufferId, audioOutLiveBufferId),
        intArrayOf(0, 0, ttsSampleRate),
      ) { lease ->
        startTtsOfflineLiveWorker(
          inst,
          instanceId,
          textInLiveBufferId,
          audioOutLiveBufferId,
          lease.sampleRate(2),
          attachedSegmentationEngineId,
          options,
          promise,
        )
      }
    } catch (e: Exception) {
      promise.reject("TTS_OFFLINE_LIVE_PIPELINE_FAILED", "Failed to start offline live TTS pipeline: ${e.message}", e)
    }
  }

  /** Busy, voice clone and worker of a TTS live start whose buffers passed the shared check. */
  private fun startTtsOfflineLiveWorker(
    inst: TtsEngineInstance,
    instanceId: String,
    textInLiveBufferId: String,
    audioOutLiveBufferId: String,
    audioOutSampleRate: Int,
    attachedSegmentationEngineId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      // Busy, after the buffers: a running pipeline of the instance refuses the start.
      val existingPipelineId = instanceToPipeline[instanceId]
      if (existingPipelineId != null) {
        val existingWorker = StreamingPipelineRegistry.get(existingPipelineId)
        if (existingWorker != null && existingWorker.isRunning) {
          promise.reject("TTS_PIPELINE_ALREADY_RUNNING", "TTS pipeline already running for instance: $instanceId")
          return
        }
        StreamingPipelineRegistry.remove(existingPipelineId)
        instanceToPipeline.remove(instanceId)
      }

      val defaultSid = if (options.hasKey("sid")) options.getDouble("sid").toInt() else 0
      val defaultSpeed = if (options.hasKey("speed")) options.getDouble("speed").toFloat() else 1.0f
      val defaultLang = options.getString("lang")?.trim()?.takeIf { it.isNotEmpty() }

      var voiceCloneConfig: TtsVoiceCloneConfig? = null
      val refBufferId = options.getString("referenceAudioBufferId")?.trim().orEmpty()
      if (refBufferId.isNotEmpty()) {
        val refEntry = PipelineAudioRegistry.getOffline(refBufferId)
        if (refEntry == null) {
          promise.reject("TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND", "Reference audio buffer not found: $refBufferId")
          return
        }
        if (!inst.isPocket) {
          promise.reject("TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED", "Voice cloning in pipeline mode is only supported for Pocket TTS")
          return
        }
        if (refEntry.numSamples <= 0 || refEntry.sampleRate <= 0) {
          promise.reject("TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND", "Reference audio buffer is empty: $refBufferId")
          return
        }
        voiceCloneConfig = TtsVoiceCloneConfig(
          referenceBufferId = refBufferId,
          referenceText = options.getString("referenceText") ?: "",
          silenceScale = TtsGenerationOptionsParser.getSilenceScale(options),
          numSteps = TtsGenerationOptionsParser.getNumSteps(options),
          phonemeCodepoints = TtsGenerationOptionsParser.parsePhonemeCodepoints(options),
          tokens = TtsGenerationOptionsParser.parseTokens(options),
        )
      }

      val defaultNumSteps =
        if (TtsGenerationOptionsParser.hasNumSteps(options)) {
          TtsGenerationOptionsParser.getNumSteps(options)
        } else {
          null
        }

      if (
        defaultNumSteps != null &&
        voiceCloneConfig == null &&
        TtsGenerationOptionsParser.rejectNumStepsIfInvalid(
          inst,
          options,
          promise,
          "TTS_OFFLINE_LIVE_PIPELINE_FAILED"
        )
      ) {
        return
      }

      val worker = TtsOfflineLivePipelineWorker(
        pipelineId = UUID.randomUUID().toString(),
        attachedSegmentationEngineId = attachedSegmentationEngineId,
        textInput = OfflineLivePipelineWorker.TextInput(
          liveTextEntry = TextPipelineRegistry.liveHandle(textInLiveBufferId),
        ),
        ttsInstance = inst,
        audioOutputEntry = PipelineAudioRegistry.liveHandle(audioOutLiveBufferId, audioOutSampleRate),
        defaultSid = defaultSid,
        defaultSpeed = defaultSpeed,
        defaultLang = defaultLang,
        defaultNumSteps = defaultNumSteps,
        defaultPhonemeCodepoints = TtsGenerationOptionsParser.parsePhonemeCodepoints(options),
        defaultTokens = TtsGenerationOptionsParser.parseTokens(options),
        voiceClone = voiceCloneConfig,
      )

      val pipelineId = StreamingPipelineRegistry.registerAndStart(worker) { completion ->
        emitPipelineCompletedEvent(completion)
      }
      instanceToPipeline[instanceId] = pipelineId

      val out = Arguments.createMap()
      out.putString("pipelineId", pipelineId)
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject("TTS_OFFLINE_LIVE_PIPELINE_FAILED", "Failed to start offline live TTS pipeline: ${e.message}", e)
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

      reactContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("streamingPipelineCompleted", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }

  private companion object {
    /**
     * Live text in (recording), the optional live segment buffer, live audio out (recording, at
     * the model's rate). No cursor: the worker reads committed text segments.
     */
    val TTS_LIVE_START =
      LiveStartSpec(
        StartCodesId.Tts,
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.IN, LiveBufNeed.RECORDING),
        LiveBufferSpec(
          LiveBufKind.LIVE_SEG,
          LiveBufRole.IN,
          optional = true,
        ),
        LiveBufferSpec(
          LiveBufKind.LIVE_AUDIO,
          LiveBufRole.OUT,
          LiveBufNeed.RECORDING,
        ),
      )
  }
}
