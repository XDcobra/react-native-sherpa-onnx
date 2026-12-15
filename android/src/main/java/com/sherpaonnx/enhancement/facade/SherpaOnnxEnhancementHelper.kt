package com.sherpaonnx.enhancement.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableNativeMap
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.enhancement.core.EnhancementErrorCodes
import com.sherpaonnx.enhancement.core.EnhancementResultMapper
import com.sherpaonnx.enhancement.core.NativeEnhanceAudio
import com.sherpaonnx.enhancement.pipeline.EnhancementOfflineLivePipelineWorker
import com.sherpaonnx.enhancement.pipeline.EnhancementPipelineWorker
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import java.util.UUID

internal class SherpaOnnxEnhancementHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectEnhancementModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?,
) {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine) and the streaming
   * pipeline of each instance (a new start replaces it, the same quiesce step stops it).
   */
  private val livePipelines = InstancePipelines()
  private val onlinePipelines = InstancePipelines()

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    onlinePipelines.stopAll()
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

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (enhancement/sherpa-onnx-enhancement-init.h: envelope, rows, kind, detect or validate),
   * re-inits the id in the engine registry and names the code of a failure (the enhancement code
   * row).
   */
  fun initializeEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    initialize(instanceId, options, online = false, promise)
  }

  fun initializeStreamingEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    initialize(instanceId, options, online = true, promise)
  }

  private fun initialize(instanceId: String, options: ReadableMap, online: Boolean, promise: Promise) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = if (online) {
        nativeInitializeOnline(instanceId, optionMap, modelPaths, Runnable { onlinePipelines.stopActive(instanceId) })
      } else {
        nativeInitializeOffline(instanceId, optionMap, modelPaths, Runnable { livePipelines.stopActive(instanceId) })
      } as? HashMap<String, Any>
      if (result == null) {
        promise.reject(EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED, "Enhancement initialize returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
          result["error"] as? String ?: "Failed to initialize enhancement",
          ProviderErrors.reportOf(result),
        )
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      ProviderErrors.putExecutionProvider(out, result)
      out.putString("modelType", (result["modelType"] as? String) ?: "unknown")
      out.putInt("sampleRate", (result["sampleRate"] as? Number)?.toInt() ?: 0)
      if (online) {
        out.putInt("frameShiftInSamples", (result["frameShiftInSamples"] as? Number)?.toInt() ?: 0)
      } else {
        out.putArray(
          "detectedModels",
          EnhancementResultMapper.detectedModelsToWritableArray(
            result["detectedModels"] as? ArrayList<*>
          ),
        )
      }
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(EnhancementErrorCodes.TAG, "Failed to initialize enhancement", e)
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_INIT_FAILED,
        "Failed to initialize enhancement: ${e.message}",
        e,
      )
    }
  }

  fun enhanceOfflineAudioBuffers(
    instanceId: String,
    audioInBufferId: String,
    audioOutBufferId: String,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the one shared preflight
    // (input kind, existence, not empty; then the output: an empty in-memory offline buffer),
    // the same on both platforms.
    try {
      nativeCheckOffline(instanceId)
      OfflineRun.preflight(OfflineRun.ENHANCEMENT, audioInBufferId, audioOutBufferId = audioOutBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
    val audioOutEntry = PipelineAudioRegistry.getOffline(audioOutBufferId) as? OfflineEntry.InMemory
    if (audioInEntry == null || audioOutEntry == null) {
      // Released between the preflight and here.
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: ${if (audioInEntry == null) audioInBufferId else audioOutBufferId}",
      )
      return
    }

    try {
      // The run holds a native lease on the engine from the buffer read to the result.
      val audio = runOfflineFromBuffer(instanceId, audioInBufferId)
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
    } catch (e: NativeCodedException) {
      // The input buffer itself failed (missing, file changed in place, bad range).
      rejectCoded(promise, e)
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
    // The instance first (blank id, no usable engine: coded), then the sample buffer.
    try {
      nativeGetSampleRate(instanceId)
      OfflineRun.preflight(OfflineRun.ENHANCEMENT, bufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(bufferId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $bufferId",
      )
      return
    }

    try {
      val result = nativeSetVoiceSampleFromBuffer(instanceId, bufferId)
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
    } catch (e: NativeCodedException) {
      // The sample buffer itself failed (missing, file changed in place, bad range).
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(
        EnhancementErrorCodes.ENHANCEMENT_FAILED,
        "Failed to set VoxLock voice sample: ${e.message}",
        e,
      )
    }
  }

  fun getSampleRate(instanceId: String, promise: Promise) {
    try {
      // Native answers for an offline or a streaming engine of the id; throws coded when it is neither.
      promise.resolve(nativeGetSampleRate(instanceId))
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    }
  }

  fun destroyEnhancement(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnloadOffline(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  fun startEnhancementPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    onlinePipelines.reserve(instanceId).use { reservation ->
      startEnhancementPipeline(reservation, instanceId, audioInLiveBufferId, audioOutLiveBufferId, promise)
    }
  }

  private fun startEnhancementPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded); its rate is the model's, never 0.
    val denoiserSampleRate = try {
      nativeCheckOnline(instanceId)
      nativeGetOnlineSampleRate(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
        if (!onlinePipelines.replaceActive(instanceId)) {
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
          onlinePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init of the id ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            EnhancementErrorCodes.ENHANCEMENT_INSTANCE_NOT_FOUND,
            "Enhancement instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }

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
    try {
      // Deferred-free (see destroyEnhancement).
      nativeUnloadOnline(instanceId, Runnable { onlinePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(EnhancementErrorCodes.ENHANCEMENT_DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  fun startEnhancementOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startEnhancementOfflineLivePipeline(
        reservation, instanceId, audioInLiveBufferId, audioOutLiveBufferId, options, promise,
      )
    }
  }

  private fun startEnhancementOfflineLivePipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure.
      nativeCheckOffline(instanceId)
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
      promise.withLiveStart(
        ENHANCEMENT_OFFLINE_LIVE_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, audioOutLiveBufferId),
      ) { lease ->
        val pipelineId = "live_offline_enh_${UUID.randomUUID()}"
        if (!livePipelines.replaceActive(instanceId)) {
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
        StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          livePipelines.clear(instanceId, pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init of the id ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            EnhancementErrorCodes.ENHANCEMENT_INSTANCE_NOT_FOUND,
            "Enhancement instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }
        promise.resolve(WritableNativeMap().apply { putString("pipelineId", pipelineId) })
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(EnhancementErrorCodes.PIPELINE_FAILED, e.message ?: "live offline enhancement failed", e)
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

    /** The model rate of the streaming engine of the id (its own registry, never the offline one). */
    fun onlineSampleRate(instanceId: String): Int = nativeGetOnlineSampleRate(instanceId)

    fun frameShift(instanceId: String): Int = nativeGetFrameShift(instanceId)

    /**
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map. The native side resolves everything first (a failure
     * leaves the old engine untouched), then re-inits the id in the engine registry and runs
     * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine
     * to end. Returns success with the model facts, or `code` (the enhancement code row of the
     * shared C++) and `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitializeOffline(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeOnline(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    // Every call below holds a native lease on the engine for its duration and throws a coded
    // ENHANCEMENT_INVALID_ARGUMENT / ENHANCEMENT_INSTANCE_NOT_FOUND when the id has no usable engine.
    @JvmStatic
    private external fun nativeCheckOffline(instanceId: String)

    @JvmStatic
    private external fun nativeCheckOnline(instanceId: String)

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
    private external fun nativeGetOnlineSampleRate(instanceId: String): Int

    @JvmStatic
    private external fun nativeGetFrameShift(instanceId: String): Int

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnloadOffline(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeUnloadOnline(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
