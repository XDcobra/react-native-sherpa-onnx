package com.sherpaonnx.punctuation.facade

import com.sherpaonnx.errors.ProviderErrors
import android.os.SystemClock
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.detect.ModelPathValidationNative
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.punctuation.config.PunctuationInitOptionsParser
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.pipeline.PunctuationPipelineWorker
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

class SherpaOnnxOnlinePunctuationHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectPunctuationModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?
) {
  companion object {
    /** Live text in (segment cursor) and live text out, both recording. */
    private val PUNCTUATION_ONLINE_START =
      LiveStartSpec(
        StartCodesId.Punctuation,
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )

    private val onlineInstanceIds = ConcurrentHashMap.newKeySet<String>()

    fun gateKey(instanceId: String): String = "punctOnline:$instanceId"

    fun hasOnlineInstance(instanceId: String): Boolean {
      return onlineInstanceIds.contains(instanceId) && nativeHasOnlineInstance(instanceId)
    }

    /**
     * @param closeFinalSentence the text is the last piece of an input: end it with a full
     *   stop, since the streaming model never marks the last word.
     */
    internal fun addPunctuationOnlineOrThrow(
      instanceId: String,
      text: String,
      closeFinalSentence: Boolean = false,
    ): String {
      @Suppress("UNCHECKED_CAST")
      val raw =
        nativeAddPunctuationOnline(instanceId, text, closeFinalSentence) as? HashMap<String, Any>
        ?: throw IllegalStateException("nativeAddPunctuationOnline returned null")
      val success = raw["success"] as? Boolean ?: false
      if (!success) {
        val err = raw["error"] as? String ?: "Punctuation failed"
        NativeFailures.throwIfOutOfMemory(raw, err)
        ProviderErrors.throwIfProviderFailure(raw)
        throw IllegalStateException(err)
      }
      return raw["text"] as? String ?: ""
    }

    private fun releaseOnlineSafely(instanceId: String) {
      val gateKey = gateKey(instanceId)
      NativeInstanceGate.releaseWhenIdle(gateKey) {
        try {
          nativeUnloadOnline(instanceId)
        } catch (_: Exception) {
        }
      }
    }

    @JvmStatic
    private external fun nativeInitializeOnline(
      instanceId: String,
      cnnPath: String,
      bpePath: String,
      numThreads: Int,
      provider: String,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeAddPunctuationOnline(
      instanceId: String,
      text: String,
      closeFinalSentence: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeHasOnlineInstance(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeUnloadOnline(instanceId: String)

    @JvmStatic
    private external fun nativeShutdownAllOnline()
  }

  fun shutdown() {
    val ids = onlineInstanceIds.toList()
    onlineInstanceIds.clear()
    for (id in ids) {
      releaseOnlineSafely(id)
    }
    nativeShutdownAllOnline()
  }

  fun initializeStreamingPunctuation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    if (instanceId.isBlank()) {
      promise.reject(PunctuationErrorCodes.INVALID_ARGUMENT, "instanceId is required", null)
      return
    }
    val parsed = PunctuationInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        },
        null
      )
      return
    }
    try {
      if (parsed.initMode == "custom") {
        initializeOnlinePunctuationCustom(instanceId, parsed, promise)
      } else {
        initializeOnlinePunctuationAuto(instanceId, parsed, promise)
      }
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "initializeStreamingPunctuation", e)
      promise.reject(PunctuationErrorCodes.INIT_FAILED, "Failed to initialize online punctuation: ${e.message}", e)
    }
  }

  private fun initializeOnlinePunctuationCustom(
    instanceId: String,
    parsed: PunctuationInitOptionsParser.Parsed,
    promise: Promise
  ) {
    val modelTypeStr = parsed.modelType.trim()
    if (modelTypeStr.isEmpty() || modelTypeStr == "auto") {
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        "custom init requires a concrete modelType",
        null
      )
      return
    }
    if (modelTypeStr != "cnn_bilstm") {
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        "Streaming punctuation requires cnn_bilstm; received $modelTypeStr",
        null
      )
      return
    }

    val pathStrings = parsed.modelPaths.orEmpty()
    ModelPathValidationNative.validate("punctuation", modelTypeStr, pathStrings)?.let { errorMsg ->
      promise.reject(PunctuationErrorCodes.INIT_FAILED, errorMsg, null)
      return
    }

    finishInitializeOnlineWithPaths(
      instanceId = instanceId,
      cnn = pathStrings["cnn_bilstm"]?.trim().orEmpty(),
      vocab = pathStrings["bpe_vocab"]?.trim().orEmpty(),
      parsed = parsed,
      detectedModels = arrayListOf(
        hashMapOf("type" to "cnn_bilstm", "modelDir" to "custom")
      ),
      promise = promise
    )
  }

  private fun initializeOnlinePunctuationAuto(
    instanceId: String,
    parsed: PunctuationInitOptionsParser.Parsed,
    promise: Promise
  ) {
    val modelDir = parsed.modelDir?.trim().orEmpty()
    if (modelDir.isEmpty()) {
      promise.reject(PunctuationErrorCodes.INIT_FAILED, "modelDir is required", null)
      return
    }

    val req = parsed.modelType.lowercase()
    if (req != "auto" && req != "cnn_bilstm") {
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        "Streaming punctuation requires cnn_bilstm or auto; received ${parsed.modelType}",
        null
      )
      return
    }
    val detect = nativeDetectPunctuationModel(modelDir, null, "cnn_bilstm", parsed.quantization)
    if (detect == null) {
      promise.reject(PunctuationErrorCodes.INIT_FAILED, "Punctuation model detection returned null", null)
      return
    }
    val success = detect["success"] as? Boolean ?: false
    if (!success) {
      val reason = (detect["error"] as? String)?.trim()
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        if (reason.isNullOrEmpty()) "Punctuation: model is not a valid online CNN-BiLSTM layout" else reason,
        null
      )
      return
    }
    val resolvedType = (detect["modelType"] as? String)?.trim() ?: ""
    val isStreaming = detect["isStreaming"] as? Boolean ?: false
    if (resolvedType != "cnn_bilstm" || !isStreaming) {
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        "Streaming punctuation requires online cnn_bilstm; native detect reported modelType=$resolvedType isStreaming=$isStreaming",
        null
      )
      return
    }
    @Suppress("UNCHECKED_CAST")
    val paths = detect["paths"] as? HashMap<*, *>
    val cnn = (paths?.get("cnn_bilstm") as? String)?.trim() ?: ""
    val vocab = (paths?.get("bpe_vocab") as? String)?.trim() ?: ""

    @Suppress("UNCHECKED_CAST")
    val dms = detect["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
    finishInitializeOnlineWithPaths(
      instanceId = instanceId,
      cnn = cnn,
      vocab = vocab,
      parsed = parsed,
      detectedModels = dms,
      promise = promise
    )
  }

  private fun finishInitializeOnlineWithPaths(
    instanceId: String,
    cnn: String,
    vocab: String,
    parsed: PunctuationInitOptionsParser.Parsed,
    detectedModels: ArrayList<HashMap<String, String>>,
    promise: Promise
  ) {
    if (cnn.isEmpty() || vocab.isEmpty()) {
      promise.reject(PunctuationErrorCodes.INIT_FAILED, "Punctuation: missing cnn_bilstm or bpe.vocab path", null)
      return
    }

    val threads = parsed.numThreads.toInt().coerceAtLeast(1)
    val prov = parsed.provider?.trim().takeIf { !it.isNullOrEmpty() } ?: "cpu"

    if (onlineInstanceIds.contains(instanceId)) {
      releaseOnlineSafely(instanceId)
      onlineInstanceIds.remove(instanceId)
    }

    @Suppress("UNCHECKED_CAST")
    val raw = nativeInitializeOnline(instanceId, cnn, vocab, threads, prov, parsed.debug)
      as? HashMap<String, Any>
    val ok = raw?.get("success") as? Boolean ?: false
    if (!ok) {
      val err = raw?.get("error") as? String ?: "Failed to initialize online punctuation"
      if (NativeFailures.isOutOfMemory(raw)) {
        promise.reject(
          PunctuationErrorCodes.OUT_OF_MEMORY,
          "Not enough memory to initialize online punctuation ($err)",
          null
        )
        return
      }
      ProviderErrors.rejectInit(promise, raw, PunctuationErrorCodes.INIT_FAILED, err)
      return
    }
    onlineInstanceIds.add(instanceId)

    val out = Arguments.createMap()
    out.putBoolean("success", true)
    out.putString("modelType", "cnn_bilstm")
    ProviderErrors.putExecutionProvider(out, raw)
    val arr = Arguments.createArray()
    for (m in detectedModels) {
      val w = Arguments.createMap()
      w.putString("type", m["type"] ?: "")
      w.putString("modelDir", m["modelDir"] ?: "")
      arr.pushMap(w)
    }
    out.putArray("detectedModels", arr)
    promise.resolve(out)
  }

  fun processStreamingPunctuationChunk(
    instanceId: String,
    text: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    if (!hasOnlineInstance(instanceId)) {
      promise.reject(PunctuationErrorCodes.NOT_FOUND, "Online punctuation instance not found: $instanceId")
      return
    }
    try {
      val t0 = SystemClock.elapsedRealtime()
      val normalized =
        PunctuationTextInputNormalization.normalize(
          text,
          textInputNormalization,
          PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
        )
      val gateKey = gateKey(instanceId)
      if (!NativeInstanceGate.beginUse(gateKey)) {
        promise.reject(PunctuationErrorCodes.NOT_FOUND, "Online punctuation instance released: $instanceId")
        return
      }
      val outText = try {
        addPunctuationOnlineOrThrow(instanceId, normalized)
      } finally {
        NativeInstanceGate.endUse(gateKey)
      }
      val t1 = SystemClock.elapsedRealtime()
      val out = Arguments.createMap()
      out.putString("punctuatedText", outText)
      out.putDouble("processingTimeMs", (t1 - t0).toDouble())
      promise.resolve(out)
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(
        PunctuationErrorCodes.OUT_OF_MEMORY,
        "Not enough memory for streaming punctuation (${e.message})",
        e
      )
    } catch (e: Exception) {
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(PunctuationErrorCodes.PUNCTUATE_FAILED, e.message ?: "Punctuation failed", e)
    }
  }

  /** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
  private val livePipelines = InstancePipelines()

  fun startStreamingPunctuationPipeline(
    instanceId: String,
    inputBufferId: String,
    outputBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    if (!hasOnlineInstance(instanceId)) {
      promise.reject(PunctuationErrorCodes.NOT_FOUND, "Online punctuation instance not found: $instanceId")
      return
    }
    promise.withLiveStart(PUNCTUATION_ONLINE_START, arrayOf(inputBufferId, outputBufferId)) { lease ->
      try {
        if (!livePipelines.stopActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "PUNCTUATION_PIPELINE_ALREADY_RUNNING",
            "Punctuation pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val worker = PunctuationPipelineWorker(
          pipelineId = "punct_pipeline_${UUID.randomUUID()}",
          instanceId = instanceId,
          inputEntry = TextPipelineRegistry.liveHandle(inputBufferId),
          inputCursorId = lease.cursor(0),
          outputEntry = TextPipelineRegistry.liveHandle(outputBufferId),
          textInputNormalization =
            PunctuationTextInputNormalization.resolve(
              textInputNormalization,
              PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
            ),
        )
        val pipelineId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimCursor(0) }) {
          completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          emitPipelineCompletedEvent(completion)
        }
        livePipelines.track(instanceId, pipelineId)
        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      } catch (e: Exception) {
        promise.reject(PunctuationErrorCodes.PIPELINE_FAILED, "Failed to start punctuation pipeline: ${e.message}", e)
      }
    }
  }

  fun destroyStreamingPunctuation(instanceId: String, promise: Promise) {
    onlineInstanceIds.remove(instanceId)
    releaseOnlineSafely(instanceId)
    promise.resolve(null)
  }

  private fun emitPipelineCompletedEvent(completion: StreamingPipelineCompletion) {
    try {
      val payload = Arguments.createMap().apply {
        putString("pipelineId", completion.pipelineId)
        putString("reason", completion.reason)
        putDouble("chunksProcessed", completion.chunksProcessed.toDouble())
        putDouble("unitsRead", completion.unitsRead.toDouble())
        putDouble("unitsWritten", completion.unitsWritten.toDouble())
        if (completion.error != null) putString("error", completion.error) else putNull("error")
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
}
