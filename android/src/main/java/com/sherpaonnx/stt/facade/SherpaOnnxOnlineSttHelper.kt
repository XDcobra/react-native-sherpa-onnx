package com.sherpaonnx.stt.facade

import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.stt.pipeline.SttPipelineWorker
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.core.SttPathResolver
import com.sherpaonnx.text.pipeline.TextSegment
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Helper for streaming (online) STT via shared CXX OnlineSttWrapper (JNI).
 * Manages recognizer instances and streams; auto mode scans the model directory in C++.
 */
internal class SherpaOnnxOnlineSttHelper(
  moduleInvalidated: AtomicBoolean,
  private val context: ReactApplicationContext,
  private val logTag: String
) {
  /**
   * The live pipeline of each instance (busy policy of its start; stopped by the registry's
   * quiesce step before a re-init or a destroy releases the engine). The engine itself lives in
   * the native registry: no Kotlin instance map.
   */
  private val livePipelines = InstancePipelines(moduleInvalidated)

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

  /**
   * Turns the content URIs of the file options into files (the one Android-only step). A URI that
   * cannot be resolved is left out, as before; the rest of the options go down as the caller set
   * them (the shared C++ applies every default and rule).
   */
  private fun resolveUriOptions(options: HashMap<String, Any>) {
    fun resolve(key: String, block: (String) -> String) {
      val value = (options[key] as? String)?.trim().orEmpty()
      if (value.isEmpty()) return
      try {
        options[key] = block(value)
      } catch (_: Exception) {
        options.remove(key)
      }
    }
    resolve("ruleFsts") { pathResolver.resolveFilePaths(it, "online_stt_rule_fst") }
    resolve("ruleFars") { pathResolver.resolveFilePaths(it, "online_stt_rule_far") }
    resolve("hotwordsFile") { pathResolver.resolveContentUriToFile(it, "online_stt_hotwords") }
    resolve("bpeVocab") { pathResolver.resolveContentUriToFile(it, "online_stt_bpe_vocab") }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (stt/sherpa-onnx-online-stt-init.h: envelope, rows, scan or validate), re-inits the id in the
   * engine registry and names the code of a failure (the STT code row).
   */
  fun initializeStreamingStt(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    // The id rule first (the same as the shared C++): before a content URI is turned into a file.
    if (instanceId.isBlank()) {
      promise.reject(SttErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val optionMap = typedOptionMap(options, setOf("modelPaths"))
    resolveUriOptions(optionMap)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }

    try {
      Log.i(logTag, "[SherpaOnnx:init] online-stt Create start")
      @Suppress("UNCHECKED_CAST")
      val raw = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (raw == null) {
        promise.reject(SttErrorCodes.INIT_FAILED, "Online STT init returned no result")
        return
      }
      if (raw["success"] as? Boolean != true) {
        val err = raw["error"] as? String ?: "Online STT init failed"
        Log.e(logTag, "[SherpaOnnx:init] online-stt Create branch=reject $err")
        ProviderErrors.rejectInitFailure(
          promise,
          raw["code"] as? String ?: SttErrorCodes.INIT_FAILED,
          err,
          ProviderErrors.reportOf(raw),
        )
        return
      }
      Log.i(logTag, "[SherpaOnnx:init] online-stt Create ok")
      promise.resolve(
        Arguments.createMap().apply {
          putBoolean("success", true)
          ProviderErrors.putExecutionProvider(this, raw)
          ProviderErrors.putProviderAttempts(this, ProviderErrors.reportOf(raw))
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
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startSttPipeline(reservation, instanceId, audioInLiveBufferId, textOutLiveBufferId, chunkSize, promise)
    }
  }

  private fun startSttPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    promise: Promise
  ) {
    try {
      // The instance first (blank id, no usable engine: coded), through one leased native call.
      val recognizerSampleRate = (nativeInstanceInfo(instanceId)?.get("sampleRate") as? Number)?.toInt()
        ?: throw IllegalStateException("Online STT instance info returned null: $instanceId")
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
        // Check and register under one lock: two starts at once cannot both pass.
        synchronized(livePipelines) {
          if (livePipelines.isRunning(instanceId)) {
            promise.reject("STT_PIPELINE_ALREADY_RUNNING", "STT pipeline already running for instance: $instanceId")
            return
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
            livePipelines.registerAndStart(
              worker,
              onStarted = {
                workerStarted = true
                lease.claimInput(0)
              },
            ) {
              completion ->
              livePipelines.clear(instanceId, completion.pipelineId)
              StreamingPipelineEvents.emitCompleted(context, completion)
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
          if (!reservation.commit(pipelineId)) {
            // A destroy or re-init ran since the start began and may have missed the worker.
            StreamingPipelineRegistry.stop(pipelineId)
            promise.reject(
              SttErrorCodes.INSTANCE_NOT_FOUND,
              "STT instance was destroyed or re-initialized while the pipeline started: $instanceId",
            )
            return
          }

          val out = Arguments.createMap()
          out.putString("pipelineId", pipelineId)
          promise.resolve(out)
        }
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    livePipelines.stopAll()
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
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the option rows, rule times in ms; no
     * defaults here), `modelPaths` the custom path map. The native side resolves everything first
     * (a failure leaves the old engine untouched), then re-inits the id in the engine registry
     * and runs `quiesce` (stop the live pipeline of the id) before it waits for the uses of the
     * old engine to end. Returns success, or `code` (the STT code row of the shared C++) and
     * `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** The sampleRate of the engine of the id (under a lease); throws coded. */
    @JvmStatic
    private external fun nativeInstanceInfo(instanceId: String): HashMap<String, Any>?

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

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
