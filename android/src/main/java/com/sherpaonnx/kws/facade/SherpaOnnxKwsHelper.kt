package com.sherpaonnx.kws.facade

import com.sherpaonnx.errors.ProviderErrors
import android.os.Handler
import android.os.Looper
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.kws.core.KwsErrorCodes
import com.sherpaonnx.kws.pipeline.KwsStreamingPipelineWorker
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

internal class SherpaOnnxKwsHelper(
  private val context: ReactApplicationContext,
) {
  private data class KwsInstance(
    val sampleRate: Int,
    val keywordsFile: String,
    var activePipelineId: String? = null,
  )

  private val instances = ConcurrentHashMap<String, KwsInstance>()
  private val mainHandler = Handler(Looper.getMainLooper())

  fun initializeKws(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject("KWS_INVALID_ARGUMENT", "instanceId is required")
      return
    }

    val paths = listOf("encoder", "decoder", "joiner", "tokens", "keywords")
      .associateWith { key ->
        if (options.hasKey(key) && !options.isNull(key)) {
          options.getString(key)?.trim().orEmpty()
        } else {
          ""
        }
      }
    val missing = paths.filterValues { it.isEmpty() }.keys
    if (missing.isNotEmpty()) {
      promise.reject(ERROR_INIT, "Missing required KWS paths: ${missing.joinToString(", ")}")
      return
    }

    if (instances.containsKey(instanceId)) {
      promise.reject(ERROR_INIT, "Keyword spotting instance already exists: $instanceId")
      return
    }

    try {
      val keywordsScore = optionFloat(options, "keywordsScore", 1.5f)
      val keywordsThreshold = optionFloat(options, "keywordsThreshold", 0.25f)
      val maxActivePaths = optionInt(options, "maxActivePaths", 4)
      val numTrailingBlanks = optionInt(options, "numTrailingBlanks", 2)
      val numThreads = optionInt(options, "numThreads", 1).coerceAtLeast(1)
      val debug = optionBoolean(options, "debug", false)
      val provider = optionString(options, "provider", "cpu")

      @Suppress("UNCHECKED_CAST")
      val raw = nativeInitialize(
        instanceId,
        paths.getValue("encoder"),
        paths.getValue("decoder"),
        paths.getValue("joiner"),
        paths.getValue("tokens"),
        paths.getValue("keywords"),
        keywordsScore,
        keywordsThreshold,
        numTrailingBlanks,
        maxActivePaths,
        numThreads,
        provider,
        debug,
      ) as? HashMap<String, Any>
      val ok = raw?.get("success") as? Boolean ?: false
      if (!ok) {
        val err = raw?.get("error") as? String ?: "Keyword spotting init failed"
        if (NativeFailures.isOutOfMemory(raw)) {
          ProviderErrors.rejectOutOfMemory(promise, raw, KwsErrorCodes.OUT_OF_MEMORY, "Not enough memory to initialize keyword spotting ($err)")
          return
        }
        ProviderErrors.rejectInit(promise, raw, ERROR_INIT, err)
        return
      }

      // The spotter's own input rate, as iOS reads it from the same engine wrapper.
      val sampleRate = (raw?.get("sampleRate") as? Number)?.toInt() ?: 0
      if (sampleRate <= 0) {
        nativeUnload(instanceId)
        ProviderErrors.rejectInit(promise, raw, ERROR_INIT, "Keyword spotting init gave no sample rate")
        return
      }
      val inst = KwsInstance(
        sampleRate = sampleRate,
        keywordsFile = paths.getValue("keywords"),
      )
      val existing = instances.putIfAbsent(instanceId, inst)
      if (existing != null) {
        nativeUnload(instanceId)
        promise.reject(ERROR_INIT, "Keyword spotting instance already exists: $instanceId")
        return
      }

      val keywordsFilePath = paths.getValue("keywords")
      val keywordsFileLines = try {
        java.io.File(keywordsFilePath).useLines { seq ->
          seq.count { line -> line.isNotBlank() && !line.trimStart().startsWith("#") }
        }
      } catch (e: Exception) {
        Log.w(TAG, "$PREFIX keywords file unreadable path=$keywordsFilePath: ${e.message}")
        -1
      }
      Log.i(
        TAG,
        "$PREFIX initialized instanceId=$instanceId " +
          "keywordsFile=$keywordsFilePath keywordsFileLines=$keywordsFileLines " +
          "keywordsScore=$keywordsScore keywordsThreshold=$keywordsThreshold " +
          "maxActivePaths=$maxActivePaths numTrailingBlanks=$numTrailingBlanks",
      )
      promise.resolve(
        Arguments.createMap().apply {
          putBoolean("success", true)
          ProviderErrors.putExecutionProvider(this, raw)
        },
      )
    } catch (e: Exception) {
      Log.e(TAG, "$PREFIX initialize failed instanceId=$instanceId: ${e.message}", e)
      try {
        nativeUnload(instanceId)
      } catch (_: Exception) {
      }
      promise.reject(ERROR_INIT, "Keyword spotting init failed: ${e.message}", e)
    }
  }

  fun startKwsPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Int?,
    keywords: String?,
    promise: Promise,
  ) {
    try {
      val inst = instances[instanceId]
      if (inst == null) {
        promise.reject(
          "KWS_PIPELINE_INSTANCE_NOT_FOUND",
          "Keyword spotting instance not found: $instanceId",
        )
        return
      }

      promise.withLiveStart(
        KWS_START,
        arrayOf(audioInLiveBufferId, textOutLiveBufferId),
        intArrayOf(inst.sampleRate, 0),
      ) { lease ->
        synchronized(inst) {
          val existingPipelineId = inst.activePipelineId
          if (!existingPipelineId.isNullOrBlank()) {
            val existingWorker = StreamingPipelineRegistry.get(existingPipelineId)
            if (existingWorker != null && existingWorker.isRunning) {
              promise.reject(
                "KWS_PIPELINE_ALREADY_RUNNING",
                "Keyword spotting pipeline already running for instance: $instanceId",
              )
              return
            }
            StreamingPipelineRegistry.remove(existingPipelineId)
            inst.activePipelineId = null
          }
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
            "keywordsOverridePreview=${keywordsOverride.take(160).ifEmpty { "(empty→keywordsFile)" }} " +
            "keywordsFile=${inst.keywordsFile}",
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
          return
        }
        val labels = extractKeywordLabels(keywordsOverride)

        val worker = KwsStreamingPipelineWorker(
          pipelineId = pipelineId,
          instanceId = instanceId,
          streamId = streamId,
          inputEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
          input = lease.liveAudioInput(0, audioInLiveBufferId),
          outputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          sampleRate = inst.sampleRate,
          chunkSize = chunkSize ?: KwsStreamingPipelineWorker.DEFAULT_CHUNK_SIZE,
        )

        var workerStarted = false
        try {
          StreamingPipelineRegistry.registerAndStart(
            worker,
            onStarted = {
              workerStarted = true
              lease.claimInput(0)
            },
          ) { completion ->
            emitPipelineCompletedEvent(completion)
            synchronized(inst) {
              if (inst.activePipelineId == pipelineId) {
                inst.activePipelineId = null
              }
            }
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

        Log.i(
          TAG,
          "$PREFIX pipeline start instanceId=$instanceId pipelineId=$pipelineId " +
            "chunkSize=${chunkSize ?: KwsStreamingPipelineWorker.DEFAULT_CHUNK_SIZE} " +
            "streamId=$streamId " +
            "keywordsOverrideChars=${keywordsOverride.length} " +
            "keywordsOverrideLines=$overrideLines " +
            "keywordLabels=${labels.joinToString("|").ifEmpty { "(none/file)" }} " +
            "keywordsFile=${inst.keywordsFile}",
        )
        promise.resolve(
          Arguments.createMap().apply { putString("pipelineId", pipelineId) },
        )
      }
    } catch (e: NativeOutOfMemoryException) {
      Log.e(TAG, "$PREFIX startKwsPipeline out of memory: ${e.message}", e)
      promise.reject(
        KwsErrorCodes.OUT_OF_MEMORY,
        "Not enough memory to start keyword spotting pipeline (${e.message})",
        e,
      )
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
      val inst = instances.remove(instanceId)
      if (inst != null) {
        val pipelineId = synchronized(inst) {
          val id = inst.activePipelineId
          inst.activePipelineId = null
          id
        }
        if (!pipelineId.isNullOrBlank()) {
          // Join worker fully before destroying the spotter (stream vs spotter free race).
          StreamingPipelineRegistry.stop(pipelineId)
          StreamingPipelineRegistry.remove(pipelineId)
        }
        val gateKey = "kws:$instanceId"
        val inFlight = NativeInstanceGate.inFlight(gateKey)
        if (inFlight > 0) {
          Log.w(TAG, "$PREFIX UNLOAD_DURING_COMPUTE instanceId=$instanceId inFlight=$inFlight")
        }
        NativeInstanceGate.releaseWhenIdle(gateKey) {
          try {
            nativeUnload(instanceId)
          } catch (_: Exception) {
          }
        }
      }
      Log.i(TAG, "$PREFIX unloaded instanceId=$instanceId found=${inst != null}")
      promise.resolve(null)
    } catch (e: Exception) {
      Log.e(TAG, "$PREFIX unload failed instanceId=$instanceId: ${e.message}", e)
      promise.reject(ERROR_INTERNAL, "Keyword spotting unload failed: ${e.message}", e)
    }
  }

  fun shutdown() {
    instances.keys.toList().forEach { instanceId ->
      try {
        val inst = instances.remove(instanceId) ?: return@forEach
        val pipelineId = synchronized(inst) {
          val id = inst.activePipelineId
          inst.activePipelineId = null
          id
        }
        if (!pipelineId.isNullOrBlank()) {
          StreamingPipelineRegistry.stop(pipelineId)
          StreamingPipelineRegistry.remove(pipelineId)
        }
        NativeInstanceGate.releaseWhenIdle("kws:$instanceId") {
          try {
            nativeUnload(instanceId)
          } catch (_: Exception) {
          }
        }
      } catch (e: Exception) {
        Log.w(TAG, "$PREFIX shutdown release failed instanceId=$instanceId: ${e.message}")
      }
    }
    try {
      nativeShutdownAll()
    } catch (_: Exception) {
    }
  }

  private fun emitPipelineCompletedEvent(completion: StreamingPipelineCompletion) {
    // Match iOS completion watcher: deliver RN events on the main looper.
    val emit = Runnable {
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
      }
    }
    if (Looper.myLooper() == Looper.getMainLooper()) {
      emit.run()
    } else {
      mainHandler.post(emit)
    }
  }

  private fun optionString(options: ReadableMap, key: String, fallback: String): String =
    if (options.hasKey(key) && !options.isNull(key)) {
      options.getString(key)?.trim().orEmpty().ifEmpty { fallback }
    } else {
      fallback
    }

  private fun optionInt(options: ReadableMap, key: String, fallback: Int): Int =
    if (options.hasKey(key) && !options.isNull(key)) options.getDouble(key).toInt() else fallback

  private fun optionFloat(options: ReadableMap, key: String, fallback: Float): Float =
    if (options.hasKey(key) && !options.isNull(key)) options.getDouble(key).toFloat() else fallback

  private fun optionBoolean(options: ReadableMap, key: String, fallback: Boolean): Boolean =
    if (options.hasKey(key) && !options.isNull(key)) options.getBoolean(key) else fallback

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
    private const val ERROR_INIT = "KWS_INIT_FAILED"
    private const val ERROR_INTERNAL = "KWS_INTERNAL_ERROR"

    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      encoder: String,
      decoder: String,
      joiner: String,
      tokens: String,
      keywordsFile: String,
      keywordsScore: Float,
      keywordsThreshold: Float,
      numTrailingBlanks: Int,
      maxActivePaths: Int,
      numThreads: Int,
      provider: String,
      debug: Boolean,
    ): HashMap<String, Any>?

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

    @JvmStatic
    private external fun nativeHasInstance(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeUnload(instanceId: String)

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
