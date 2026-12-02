package com.sherpaonnx.tts.core

import android.os.Handler
import android.os.Looper
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.text.pipeline.LiveTextEntry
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
  private val ttsInitExecutor = Executors.newSingleThreadExecutor()

  private val initializationService = TtsInitializationService(
    context,
    repository,
    detectTtsModel,
    mainHandler,
    ttsInitExecutor
  )

  private val ttsSynthesisExecutor = Executors.newSingleThreadExecutor { runnable ->
    Thread(runnable, "SherpaOnnx-tts-synthesis")
  }

  private val batchGenerationService =
    TtsBatchGenerationService(repository, reactContext, ttsSynthesisExecutor)

  private val lifecycleService = TtsLifecycleService(
    repository,
    ttsInitExecutor,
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
      val inst = repository.get(instanceId)
      if (inst == null || !inst.hasEngine()) {
        promise.reject("TTS_PIPELINE_INSTANCE_NOT_FOUND", "TTS engine instance not found: $instanceId")
        return
      }

      val textInEntry = TextPipelineRegistry.getLive(textInLiveBufferId)
      if (textInEntry == null) {
        promise.reject("TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND", "Input live text buffer not found: $textInLiveBufferId")
        return
      }

      val audioOutEntry = PipelineAudioRegistry.getLive(audioOutLiveBufferId)
      if (audioOutEntry == null) {
        promise.reject("TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND", "Output live audio buffer not found: $audioOutLiveBufferId")
        return
      }

      if (textInEntry.state != LiveTextEntry.State.RECORDING) {
        promise.reject("TTS_PIPELINE_BUFFER_NOT_RECORDING", "Input text buffer is not in recording state")
        return
      }

      if (audioOutEntry.state != LiveEntry.State.RECORDING) {
        promise.reject("TTS_PIPELINE_BUFFER_NOT_RECORDING", "Output audio buffer is not in recording state")
        return
      }

      val ttsSampleRate = inst.dispatchSampleRate()
      if (audioOutEntry.sampleRate != ttsSampleRate) {
        promise.reject(
          "TTS_PIPELINE_SAMPLE_RATE_MISMATCH",
          "Output buffer sample rate (${audioOutEntry.sampleRate}) does not match TTS model sample rate ($ttsSampleRate)"
        )
        return
      }

      val attachedSegmentationEngineId =
        options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject("TTS_INVALID_ARGUMENT", "attachedSegmentationEngineId is required")
        return
      }

      val segmentLiveBufferId = options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isNotEmpty()) {
        val segmentEntry = SegmentPipelineRegistry.getLive(segmentLiveBufferId)
        if (segmentEntry == null) {
          promise.reject("SEGMENT_BUFFER_NOT_FOUND", "Input live segment buffer not found: $segmentLiveBufferId")
          return
        }
      }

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
        textInput = OfflineLivePipelineWorker.TextInput(liveTextEntry = textInEntry),
        ttsInstance = inst,
        audioOutputEntry = audioOutEntry,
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
}
