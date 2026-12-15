package com.sherpaonnx.kws.facade

import com.sherpaonnx.bridge.JniWritables
import com.sherpaonnx.errors.ProviderErrors
import android.os.Handler
import android.os.Looper
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.kws.core.KwsErrorCodes
import com.sherpaonnx.kws.pipeline.KwsStreamingPipelineWorker
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.rejectCoded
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
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

internal class SherpaOnnxKwsHelper(
  moduleInvalidated: AtomicBoolean,
  private val context: ReactApplicationContext,
) {
  /**
   * The streaming pipeline of each instance (single-stream busy policy of its start; stopped by
   * the registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines(moduleInvalidated)

  private val mainHandler = Handler(Looper.getMainLooper())

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (kws/sherpa-onnx-kws-init.h: rows and the required model paths), re-inits the id in the engine
   * registry and names the code of a failure (the KWS code row).
   */
  fun initializeKws(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      val initOptions = typedOptionMap(options)

      @Suppress("UNCHECKED_CAST")
      val result = nativeInitialize(
        instanceId,
        initOptions,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(KwsErrorCodes.INIT_FAILED, "Keyword spotting initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message =
          (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Keyword spotting init failed"
        Log.e(TAG, "$PREFIX initialize failed instanceId=$instanceId: $message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: KwsErrorCodes.INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      Log.i(TAG, "$PREFIX initialized instanceId=$instanceId options=${initOptions.keys.sorted()}")
      promise.resolve(JniWritables.soValueMap(result, KwsErrorCodes.INIT_FAILED))
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(KwsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(KwsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      Log.e(TAG, "$PREFIX initialize failed instanceId=$instanceId: ${e.message}", e)
      promise.reject(KwsErrorCodes.INIT_FAILED, "Keyword spotting init failed: ${e.message}", e)
    }
  }

  fun startKwsPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    keywords: String?,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startKwsPipeline(reservation, instanceId, audioInLiveBufferId, textOutLiveBufferId, chunkSize, keywords, promise)
    }
  }

  private fun startKwsPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    keywords: String?,
    promise: Promise,
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure. The
      // spotter's own input rate is read from the engine (iOS reads it from the same wrapper).
      @Suppress("UNCHECKED_CAST")
      val info = nativeInstanceInfo(instanceId) as? HashMap<String, Any>
        ?: throw IllegalStateException("nativeInstanceInfo returned null")
      val sampleRate = (info["sampleRate"] as? Number)?.toInt() ?: 0
      if (sampleRate <= 0) throw IllegalStateException("nativeInstanceInfo gave no sample rate")
      // The raw request goes to the shared native rule (unset or <= 0 gives the default, a
      // fractional or too large value is rejected); nothing here narrows it first.
      val resolvedChunkSize = nativeResolveChunkSize(chunkSize ?: 0.0, sampleRate)
      if (resolvedChunkSize <= 0) {
        promise.reject(KwsErrorCodes.INVALID_ARGUMENT, nativeChunkSizeMessage(sampleRate))
        return
      }

      promise.withLiveStart(
        KWS_START,
        arrayOf(audioInLiveBufferId, textOutLiveBufferId),
        intArrayOf(sampleRate, 0),
      ) { lease ->
        // One stream per instance: a second start while one runs is refused (not replaced).
        if (livePipelines.isRunning(instanceId)) {
          promise.reject(
            "KWS_PIPELINE_ALREADY_RUNNING",
            "Keyword spotting pipeline already running for instance: $instanceId",
          )
          return@withLiveStart
        }

        val pipelineId = UUID.randomUUID().toString()
        val streamId = "kws_stream_$pipelineId"
        val keywordsOverride = normalizeCreateStreamKeywords(keywords?.trim().orEmpty())
        val overrideLines = if (keywordsOverride.isEmpty()) {
          0
        } else {
          keywordsOverride.count { it == '/' } + 1
        }
        Log.i(
          TAG,
          "$PREFIX createStream begin instanceId=$instanceId streamId=$streamId " +
            "keywordsOverrideChars=${keywordsOverride.length} " +
            "keywordsOverrideLines=$overrideLines " +
            "keywordsOverridePreview=${keywordsOverride.take(160).ifEmpty { "(empty→keywordsFile)" }}",
        )

        val created = nativeCreateStream(instanceId, streamId, keywordsOverride)
        if (!created) {
          Log.e(
            TAG,
            "$PREFIX createStream failed instanceId=$instanceId " +
              "preview=${keywordsOverride.take(160)}",
          )
          promise.reject(
            "PIPELINE_FAILED",
            "Keyword stream creation failed: keywords could not be encoded against this model's tokens.txt. " +
              "Omit keywords to use the engine keywords file, or pass only in-vocabulary tokens.",
          )
          return@withLiveStart
        }
        val labels = extractKeywordLabels(keywordsOverride)

        val worker = KwsStreamingPipelineWorker(
          pipelineId = pipelineId,
          instanceId = instanceId,
          streamId = streamId,
          inputEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
          input = lease.liveAudioInput(0, audioInLiveBufferId),
          outputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          sampleRate = sampleRate,
          chunkSize = resolvedChunkSize,
        )

        var workerStarted = false
        val registeredId = try {
          livePipelines.registerAndStart(
            worker,
            onStarted = {
              workerStarted = true
              lease.claimInput(0)
            },
          ) { completion ->
            livePipelines.clear(instanceId, completion.pipelineId)
            emitPipelineCompletedEvent(completion)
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
        if (!reservation.commit(registeredId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(registeredId)
          promise.reject(
            KwsErrorCodes.INSTANCE_NOT_FOUND,
            "Keyword spotting instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }

        Log.i(
          TAG,
          "$PREFIX pipeline start instanceId=$instanceId pipelineId=$registeredId " +
            "chunkSize=$resolvedChunkSize " +
            "streamId=$streamId " +
            "keywordsOverrideChars=${keywordsOverride.length} " +
            "keywordsOverrideLines=$overrideLines " +
            "keywordLabels=${labels.joinToString("|").ifEmpty { "(none/file)" }}",
        )
        promise.resolve(
          Arguments.createMap().apply { putString("pipelineId", registeredId) },
        )
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: NativeOutOfMemoryException) {
      Log.e(TAG, "$PREFIX startKwsPipeline out of memory: ${e.message}", e)
      promise.reject(
        KwsErrorCodes.OUT_OF_MEMORY,
        "Not enough memory to start keyword spotting pipeline (${e.message})",
        e,
      )
    } catch (e: OutOfMemoryError) {
      promise.reject(KwsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      Log.e(TAG, "$PREFIX startKwsPipeline failed: ${e.message}", e)
      promise.reject(
        "PIPELINE_FAILED",
        "Failed to start keyword spotting pipeline: ${e.message}",
        e,
      )
    }
  }

  fun destroyKws(instanceId: String, promise: Promise) {
    try {
      Log.i(TAG, "$PREFIX unload begin instanceId=$instanceId")
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop (the worker
      // is joined before the engine is released: stream vs spotter free race) and releases the
      // engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e(TAG, "$PREFIX unload failed instanceId=$instanceId: ${e.message}", e)
      promise.reject(KwsErrorCodes.DESTROY_FAILED, "Keyword spotting unload failed: ${e.message}", e)
    }
  }

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    try {
      nativeShutdownAll()
    } catch (_: Exception) {
    }
  }

  private fun emitPipelineCompletedEvent(completion: StreamingPipelineCompletion) {
    // Match iOS completion watcher: deliver RN events on the main looper.
    val emit = Runnable { StreamingPipelineEvents.emitCompleted(context, completion) }
    if (Looper.myLooper() == Looper.getMainLooper()) {
      emit.run()
    } else {
      mainHandler.post(emit)
    }
  }

  companion object {
    /** Live audio in (cursor, spotter rate) and live text out, both recording. */
    private val KWS_START =
      LiveStartSpec(
        StartCodesId.Kws,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true, pin = true),
        LiveBufferSpec(
          LiveBufKind.LIVE_TEXT,
          LiveBufRole.OUT,
          LiveBufNeed.RECORDING,
        ),
      )

    private const val TAG = "SherpaOnnxKws"
    private const val PREFIX = "[SherpaOnnx:kws]"

    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** The instance first (coded failure without a usable engine); the spotter's input rate. */
    @JvmStatic
    private external fun nativeInstanceInfo(instanceId: String): HashMap<String, Any>?

    @JvmStatic
    external fun nativeCreateStream(
      instanceId: String,
      streamId: String,
      keywords: String,
    ): Boolean

    @JvmStatic
    external fun nativeAcceptWaveform(
      instanceId: String,
      streamId: String,
      sampleRate: Int,
      samples: FloatArray,
    )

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
    external fun nativeResetStream(instanceId: String, streamId: String)

    @JvmStatic
    external fun nativeReleaseStream(instanceId: String, streamId: String)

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
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}

/** keywords.txt body (one line per keyword) → sherpa createStream `/` format. */
internal fun normalizeCreateStreamKeywords(raw: String): String {
  if (raw.isBlank()) {
    return ""
  }
  return raw.lineSequence()
    .map { it.trim() }
    .filter { it.isNotEmpty() }
    .joinToString("/")
}

internal fun extractKeywordLabels(normalizedOrRaw: String): List<String> {
  if (normalizedOrRaw.isBlank()) {
    return emptyList()
  }
  val lines = if (normalizedOrRaw.contains('/')) {
    normalizedOrRaw.split('/')
  } else {
    normalizedOrRaw.lines()
  }
  return lines.mapNotNull { line ->
    val at = line.lastIndexOf('@')
    if (at < 0 || at == line.lastIndex) {
      null
    } else {
      line.substring(at + 1).trim().takeIf { it.isNotEmpty() }
    }
  }
}
