package com.sherpaonnx.stt.facade

import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.detect.ModelPathValidationNative
import com.sherpaonnx.errors.NativeOutOfMemoryException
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
import com.sherpaonnx.stt.config.OnlineSttInitOptionsParser
import com.sherpaonnx.stt.pipeline.SttPipelineWorker
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.core.SttPathResolver
import com.sherpaonnx.text.pipeline.TextSegment
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

/**
 * Helper for streaming (online) STT via shared CXX OnlineSttWrapper (JNI).
 * Manages recognizer instances and streams; auto mode scans the model directory in C++.
 */
internal class SherpaOnnxOnlineSttHelper(
  private val context: ReactApplicationContext,
  private val logTag: String
) {
  private data class OnlineSttInstance(
    val sampleRate: Int,
    var activePipelineId: String? = null,
  )

  private val instances = ConcurrentHashMap<String, OnlineSttInstance>()

  private fun getInstance(instanceId: String): OnlineSttInstance? = instances[instanceId]

  private val pathResolver = SttPathResolver(context)

  private fun emitLiveTextSegmentEvent(
    liveBufferId: String,
    segment: TextSegment,
    totalSegments: Int,
  ) {
    try {
      val payload = Arguments.createMap().apply {
        putString("liveBufferId", liveBufferId)
        putInt("totalSegments", totalSegments)
        putString("source", segment.source)
        putInt("segmentIndex", segment.segmentIndex)
        putInt("utf16Length", segment.text.length)
      }

      context
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("pipelineLiveTextSegmentAppended", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }

  private data class ResolvedOptionalPaths(
    val hotwordsFile: String,
    val ruleFsts: String,
    val ruleFars: String,
    val bpeVocab: String,
  )

  private fun resolveOptionalPaths(parsed: OnlineSttInitOptionsParser.Parsed): ResolvedOptionalPaths {
    val resolvedRuleFsts = try {
      pathResolver.resolveFilePaths(parsed.ruleFsts.orEmpty().trim(), "online_stt_rule_fst")
    } catch (_: Exception) {
      ""
    }
    val resolvedRuleFars = try {
      pathResolver.resolveFilePaths(parsed.ruleFars.orEmpty().trim(), "online_stt_rule_far")
    } catch (_: Exception) {
      ""
    }
    var resolvedHotwordsFile = parsed.hotwordsFile?.trim().orEmpty()
    if (resolvedHotwordsFile.isNotEmpty()) {
      try {
        resolvedHotwordsFile =
          pathResolver.resolveContentUriToFile(resolvedHotwordsFile, "online_stt_hotwords")
      } catch (_: Exception) {
        resolvedHotwordsFile = ""
      }
    }
    var resolvedBpeVocab = parsed.bpeVocab?.trim().orEmpty()
    if (resolvedBpeVocab.isNotEmpty()) {
      try {
        resolvedBpeVocab =
          pathResolver.resolveContentUriToFile(resolvedBpeVocab, "online_stt_bpe_vocab")
      } catch (_: Exception) {
        resolvedBpeVocab = ""
      }
    }
    return ResolvedOptionalPaths(resolvedHotwordsFile, resolvedRuleFsts, resolvedRuleFars, resolvedBpeVocab)
  }

  fun initializeStreamingStt(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    if (instanceId.isEmpty()) {
      promise.reject(SttErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val parsed = OnlineSttInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        SttErrorCodes.INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        }
      )
      return
    }

    // The shared C++ applies every default; only the caller's values and resolved paths go down.
    val (hotwordsFile, ruleFsts, ruleFars, bpeVocab) = resolveOptionalPaths(parsed)
    val initOptions = HashMap<String, Any>(parsed.options).apply {
      put("hotwordsFile", hotwordsFile)
      put("ruleFsts", ruleFsts)
      put("ruleFars", ruleFars)
      parsed.modelingUnit?.let { put("modelingUnit", it) }
      put("bpeVocab", bpeVocab)
    }

    try {
      @Suppress("UNCHECKED_CAST")
      val raw = if (parsed.initMode == "custom") {
        val pathStrings = parsed.modelPaths.orEmpty()
        val modelType = (parsed.options["modelType"] as? String)?.trim().orEmpty()
        ModelPathValidationNative.validate("stt_streaming", modelType, pathStrings)?.let { errorMsg ->
          Log.e(logTag, errorMsg)
          promise.reject(SttErrorCodes.INIT_FAILED, errorMsg)
          return
        }
        Log.i(logTag, "[SherpaOnnx:init] online-stt Create custom start")
        nativeInitializeCustom(
          instanceId = instanceId,
          paths = HashMap(pathStrings),
          options = initOptions,
        ) as? HashMap<String, Any>
      } else {
        Log.i(logTag, "[SherpaOnnx:init] online-stt Create auto start")
        nativeInitialize(
          instanceId = instanceId,
          modelDir = parsed.modelDir.orEmpty(),
          options = initOptions,
        ) as? HashMap<String, Any>
      }

      val ok = raw?.get("success") as? Boolean ?: false
      if (!ok) {
        val err = raw?.get("error") as? String ?: "Online STT init failed"
        Log.e(logTag, "[SherpaOnnx:init] online-stt Create branch=reject $err")
        if (raw?.get("errorCode") == SttErrorCodes.STT_OUT_OF_MEMORY) {
          ProviderErrors.rejectOutOfMemory(promise, raw, SttErrorCodes.STT_OUT_OF_MEMORY, "Online STT init failed: $err")
        } else if (raw?.get("errorCode") == SttErrorCodes.INVALID_ARGUMENT) {
          // Invalid paths found natively before any attempt (a QNN context binary that is not a file).
          promise.reject(SttErrorCodes.INVALID_ARGUMENT, "Online STT init failed: $err")
        } else {
          ProviderErrors.rejectInit(promise, raw, SttErrorCodes.INIT_FAILED, "Online STT init failed: $err")
        }
        return
      }

      val sampleRate = nativeGetSampleRate(instanceId)
      Log.i(logTag, "[SherpaOnnx:init] online-stt Create ok sampleRate=$sampleRate")
      instances[instanceId] = OnlineSttInstance(sampleRate = sampleRate)
      promise.resolve(
        Arguments.createMap().apply {
          putBoolean("success", true)
          ProviderErrors.putExecutionProvider(this, raw as? Map<*, *>)
        },
      )
    } catch (e: OutOfMemoryError) {
      Log.e(logTag, "[SherpaOnnx:init] online-stt Create OOM ${e.message}", e)
      promise.reject(SttErrorCodes.STT_OUT_OF_MEMORY, e.message ?: "Not enough memory to load the speech-to-text model", e)
    } catch (e: Exception) {
      Log.e(logTag, "[SherpaOnnx:init] online-stt Create branch=reject ${e.message}", e)
      promise.reject(SttErrorCodes.INIT_FAILED, "Online STT init failed: ${e.message}", e)
    }
  }

  fun destroyStreamingStt(instanceId: String, promise: Promise) {
    try {
      val inst = instances.remove(instanceId) ?: run {
        nativeUnload(instanceId)
        promise.resolve(null)
        return
      }

      synchronized(inst) {
        val activePipelineId = inst.activePipelineId
        if (!activePipelineId.isNullOrBlank()) {
          StreamingPipelineRegistry.stop(activePipelineId)
          StreamingPipelineRegistry.remove(activePipelineId)
        }
        inst.activePipelineId = null
      }
      nativeUnload(instanceId)
      promise.resolve(null)
    } catch (e: Exception) {
      Log.e(logTag, "destroyStreamingStt failed: ${e.message}", e)
      promise.reject(SttErrorCodes.DESTROY_FAILED, "destroyStreamingStt failed: ${e.message}", e)
    }
  }

  fun startSttPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    promise: Promise
  ) {
    try {
      if (instanceId.isEmpty()) {
        promise.reject(SttErrorCodes.INVALID_ARGUMENT, "instanceId is required")
        return
      }
      val inst = getInstance(instanceId)
      if (inst == null || !nativeHasInstance(instanceId)) {
        promise.reject("STT_PIPELINE_INSTANCE_NOT_FOUND", "Online STT instance not found: $instanceId")
        return
      }

      val recognizerSampleRate = inst.sampleRate
      // The raw request goes to the shared native rule (unset or <= 0 gives the default, a
      // fractional or too large value is rejected); nothing here narrows it first.
      val resolvedChunkSize = nativeResolveChunkSize(chunkSize ?: 0.0, recognizerSampleRate)
      if (resolvedChunkSize <= 0) {
        promise.reject(SttErrorCodes.INVALID_ARGUMENT, nativeChunkSizeMessage(recognizerSampleRate))
        return
      }
      promise.withLiveStart(
        STT_START,
        arrayOf(audioInLiveBufferId, textOutLiveBufferId),
        intArrayOf(recognizerSampleRate, 0),
      ) { lease ->
        synchronized(inst) {
          val existingPipelineId = inst.activePipelineId
          if (!existingPipelineId.isNullOrBlank()) {
            val existingWorker = StreamingPipelineRegistry.get(existingPipelineId)
            if (existingWorker != null && existingWorker.isRunning) {
              promise.reject("STT_PIPELINE_ALREADY_RUNNING", "STT pipeline already running for instance: $instanceId")
              return
            }
            StreamingPipelineRegistry.remove(existingPipelineId)
            inst.activePipelineId = null
          }
        }

        val pipelineId = UUID.randomUUID().toString()
        val streamId = pipelineId
        val created = try {
          nativeCreateStream(instanceId, streamId, "")
        } catch (e: NativeOutOfMemoryException) {
          Log.e(logTag, "startSttPipeline OOM (native): ${e.message}", e)
          promise.reject(SttErrorCodes.STT_OUT_OF_MEMORY, e.message, e)
          return
        }
        if (!created) {
          promise.reject("PIPELINE_FAILED", "Failed to create online STT stream")
          return
        }

        val worker = SttPipelineWorker(
          pipelineId = pipelineId,
          instanceId = instanceId,
          streamId = streamId,
          sampleRate = recognizerSampleRate,
          inputEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
          input = lease.liveAudioInput(0, audioInLiveBufferId),
          outputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          chunkSize = resolvedChunkSize,
          onSegmentCommitted = { segment, totalSegments ->
            emitLiveTextSegmentEvent(textOutLiveBufferId, segment, totalSegments)
          },
        )

        var workerStarted = false
        try {
          StreamingPipelineRegistry.registerAndStart(
            worker,
            onStarted = {
              workerStarted = true
              lease.claimInput(0)
            },
          ) {
            completion -> StreamingPipelineEvents.emitCompleted(context, completion)
          }
        } catch (e: Throwable) {
          // A worker that started owns the stream (the registry stopped it, its cleanup releases
          // the stream); only a worker that never ran leaves the stream to this start.
          if (!workerStarted) {
            try {
              nativeReleaseStream(instanceId, streamId)
            } catch (_: Throwable) {
            }
          }
          throw e
        }

        synchronized(inst) {
          inst.activePipelineId = pipelineId
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      }
    } catch (e: OutOfMemoryError) {
      Log.e(logTag, "startSttPipeline OOM: ${e.message}", e)
      promise.reject(SttErrorCodes.STT_OUT_OF_MEMORY, e.message ?: "Not enough memory for speech-to-text", e)
    } catch (e: Exception) {
      Log.e(logTag, "startSttPipeline failed: ${e.message}", e)
      promise.reject("PIPELINE_FAILED", "Failed to start STT pipeline: ${e.message}", e)
    }
  }

  /** Call from Module.onCatalystInstanceDestroy to release all resources. */
  fun shutdown() {
    instances.keys.toList().forEach { instanceId ->
      try {
        val inst = instances.remove(instanceId) ?: return@forEach

        synchronized(inst) {
          val activePipelineId = inst.activePipelineId
          if (!activePipelineId.isNullOrBlank()) {
            StreamingPipelineRegistry.stop(activePipelineId)
            StreamingPipelineRegistry.remove(activePipelineId)
          }
          inst.activePipelineId = null
        }
        nativeUnload(instanceId)
      } catch (e: Exception) {
        Log.w(logTag, "shutdown: failed to release instance $instanceId: ${e.message}")
      }
    }
    nativeShutdownAll()
  }

  companion object {
    /** Live audio in (cursor, recognizer rate) and live text out, both recording. */
    private val STT_START =
      LiveStartSpec(
        StartCodesId.Stt,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true, pin = true),
        LiveBufferSpec(
          LiveBufKind.LIVE_TEXT,
          LiveBufRole.OUT,
          LiveBufNeed.RECORDING,
        ),
      )

    /**
     * `options` holds only the keys the caller set (String / Double / Boolean, TS names, rule times
     * in ms) plus the resolved hotwordsFile / ruleFsts / ruleFars / modelingUnit / bpeVocab; the
     * shared C++ applies every default.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      modelDir: String,
      options: HashMap<String, Any>,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeCustom(
      instanceId: String,
      paths: HashMap<String, String>,
      options: HashMap<String, Any>,
    ): HashMap<String, Any>?

    /**
     * The samples a pipeline worker drains per step from the raw request (0 = unset): the shared
     * default for 0 or less, -1 when the request is rejected.
     */
    @JvmStatic
    private external fun nativeResolveChunkSize(requested: Double, sampleRate: Int): Int

    /** The text of a rejected chunk size. */
    @JvmStatic
    private external fun nativeChunkSizeMessage(sampleRate: Int): String

    @JvmStatic
    external fun nativeCreateStream(
      instanceId: String,
      streamId: String,
      hotwords: String,
    ): Boolean

    @JvmStatic
    external fun nativeAcceptWaveform(
      instanceId: String,
      streamId: String,
      sampleRate: Int,
      samples: FloatArray,
    )

    /** Zero samples to append at the end of the audio, before nativeInputFinished. */
    @JvmStatic
    external fun nativeGetTailPadSamples(instanceId: String): Int

    @JvmStatic
    external fun nativeInputFinished(instanceId: String, streamId: String)

    @JvmStatic
    external fun nativeIsReady(instanceId: String, streamId: String): Boolean

    @JvmStatic
    external fun nativeDecode(instanceId: String, streamId: String)

    @JvmStatic
    external fun nativeGetResult(
      instanceId: String,
      streamId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    external fun nativeIsEndpoint(instanceId: String, streamId: String): Boolean

    @JvmStatic
    external fun nativeResetStream(instanceId: String, streamId: String)

    @JvmStatic
    external fun nativeReleaseStream(instanceId: String, streamId: String)

    @JvmStatic
    private external fun nativeGetSampleRate(instanceId: String): Int

    @JvmStatic
    private external fun nativeHasInstance(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeUnload(instanceId: String)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
