package com.sherpaonnx.tts.core

import android.os.Handler
import android.os.Looper
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReactApplicationContext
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
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import com.sherpaonnx.tts.nativeapi.TtsNative
import com.sherpaonnx.tts.pipeline.TtsOfflineLivePipelineWorker
import com.sherpaonnx.tts.config.TtsGenerationOptionsBridge
import com.sherpaonnx.tts.service.TtsBatchGenerationService
import com.sherpaonnx.tts.service.TtsInitializationService
import com.sherpaonnx.tts.service.TtsLifecycleService
import java.util.UUID
import com.sherpaonnx.lifecycle.SettlingSerialExecutor
import java.util.concurrent.atomic.AtomicBoolean

/** Thin coordinator that wires TTS services behind module-facing facades. */
internal class SherpaOnnxTtsCoordinator(
  moduleInvalidated: AtomicBoolean,
  context: ReactApplicationContext,
  detectTtsModel: (modelDir: String, assetName: String?, modelType: String?, quantization: String?) -> HashMap<String, Any>?,
) {
  private val reactContext = context
  private val mainHandler = Handler(Looper.getMainLooper())

  // Instance -> active pipeline tracking (one pipeline per engine instance). The engine itself is
  // owned by the native registry (leases); nothing about an engine is kept here.
  private val livePipelines = InstancePipelines(moduleInvalidated)

  /**
   * The quiesce step of a re-init / destroy: the live pipeline of the instance stops first, then its
   * cancellable batch generations (they reject TTS_CANCELLED).
   */
  private fun stopPipelineForInstance(instanceId: String) {
    // Revokes the starts on their way (common/SoStartReservations.h), then stops the pipeline.
    livePipelines.stopActive(instanceId)
    TtsNative.nativeStopRuns(instanceId)
  }

  /** True while the live pipeline of the instance runs (updateTtsParams is refused then). */
  private fun isPipelineRunning(instanceId: String): Boolean {
    return livePipelines.isRunning(instanceId)
  }

  private fun stopAllPipelines() {
    livePipelines.stopAll()
  }

  private val initializationService = TtsInitializationService(mainHandler, ::stopPipelineForInstance, ::isPipelineRunning)

  private val ttsSynthesisExecutor = SettlingSerialExecutor("SherpaOnnx-tts-synthesis")

  private val batchGenerationService =
    TtsBatchGenerationService(reactContext, ttsSynthesisExecutor)

  private val lifecycleService = TtsLifecycleService(
    detectTtsModel,
    ::stopPipelineForInstance,
    ::stopAllPipelines,
  )

  fun shutdown() {
    // Queued syntheses settle as TTS_CANCELLED and close their cancel leases; a running one finishes
    // before its engine is released. This is per module instance (each instance owns its executor).
    ttsSynthesisExecutor.shutdown()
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

  fun startTtsOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startTtsOfflineLivePipeline(reservation, instanceId, textInLiveBufferId, audioOutLiveBufferId, options, promise)
    }
  }

  private fun startTtsOfflineLivePipeline(
    reservation: InstancePipelines.Reservation,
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

      // The engine of the instance, from native code (a blank id or an id without a usable engine is a coded failure).
      val info = try {
        TtsNative.nativeInstanceInfo(instanceId)
      } catch (e: NativeCodedException) {
        rejectCoded(promise, e)
        return
      }
      val ttsSampleRate = (info?.get("sampleRate") as? Number)?.toInt() ?: 0

      promise.withLiveStart(
        TTS_LIVE_START,
        arrayOf(textInLiveBufferId, segmentLiveBufferId, audioOutLiveBufferId),
        intArrayOf(0, 0, ttsSampleRate),
      ) { lease ->
        startTtsOfflineLiveWorker(
          reservation,
          instanceId,
          textInLiveBufferId,
          audioOutLiveBufferId,
          lease.sampleRate(2),
          attachedSegmentationEngineId,
          options,
          promise,
        )
      }
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      promise.reject("TTS_OFFLINE_LIVE_PIPELINE_FAILED", "Failed to start offline live TTS pipeline: ${e.message}", e)
    }
  }

  /** Busy, voice clone and worker of a TTS live start whose buffers passed the shared check. */
  private fun startTtsOfflineLiveWorker(
    reservation: InstancePipelines.Reservation,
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
      if (livePipelines.isRunning(instanceId)) {
        promise.reject("TTS_PIPELINE_ALREADY_RUNNING", "TTS pipeline already running for instance: $instanceId")
        return
      }
      // A finished pipeline that is still recorded is dropped (replaceActive, not the quiesce step).
      livePipelines.pipelineOf(instanceId)?.let { StreamingPipelineRegistry.remove(it) }
      livePipelines.replaceActive(instanceId)

      val scalars = TtsGenerationOptionsBridge.scalars(options)
      val extra = TtsGenerationOptionsBridge.extra(options)

      // The check order of a start, the same on both platforms: the instance, the buffers, busy,
      // then the reference audio, then the options against the model type (policy).
      val refBufferId = options.getString("referenceAudioBufferId")?.trim().orEmpty()
      var referenceHold = 0L
      if (refBufferId.isNotEmpty()) {
        // Kotlin reads the entry to answer the voice-clone code (the hold's own failure carries another).
        val refEntry = PipelineAudioRegistry.getOffline(refBufferId)
        if (refEntry == null) {
          promise.reject("TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND", "Reference audio buffer not found: $refBufferId")
          return
        }
        if (refEntry.numSamples <= 0 || refEntry.sampleRate <= 0) {
          promise.reject("TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND", "Reference audio buffer is empty: $refBufferId")
          return
        }
        // Kept for the whole run (the worker ends the hold when it is released), like on iOS.
        referenceHold = try {
          TtsNative.nativeHoldReference(refBufferId)
        } catch (e: NativeCodedException) {
          rejectCoded(promise, e)
          return
        }
      }
      var holdOwnedByWorker = false
      try {
        // The options are resolved and checked against the model type of the engine by the shared C++
        // (numSteps support, voice clone only for Pocket), the same parser every segment runs.
        try {
          TtsNative.nativeCheckGeneration(instanceId, scalars, extra, true)
        } catch (e: NativeCodedException) {
          rejectCoded(promise, e)
          return
        }

        val worker = TtsOfflineLivePipelineWorker(
          pipelineId = UUID.randomUUID().toString(),
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          textInput = OfflineLivePipelineWorker.TextInput(
            liveTextEntry = TextPipelineRegistry.liveHandle(textInLiveBufferId),
          ),
          instanceId = instanceId,
          audioOutputEntry = PipelineAudioRegistry.liveHandle(audioOutLiveBufferId, audioOutSampleRate),
          options = scalars,
          extra = extra,
          phonemeCodepoints = TtsGenerationOptionsBridge.phonemeCodepoints(options),
          tokens = TtsGenerationOptionsBridge.tokens(options),
          referenceHold = referenceHold,
        )

        val pipelineId = livePipelines.registerAndStart(worker) { completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(reactContext, completion)
        }
        holdOwnedByWorker = true  // the worker ends the hold when it is released
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            TtsErrorCodes.INSTANCE_NOT_FOUND,
            "TTS instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      } finally {
        if (!holdOwnedByWorker && referenceHold != 0L) TtsNative.nativeReleaseReference(referenceHold)
      }
    } catch (e: Exception) {
      promise.reject("TTS_OFFLINE_LIVE_PIPELINE_FAILED", "Failed to start offline live TTS pipeline: ${e.message}", e)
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
