package com.sherpaonnx.punctuation.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.ProviderErrors
import android.os.SystemClock
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.text.pipeline.TextErrorCodes
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.concurrent.atomic.AtomicBoolean

class SherpaOnnxPunctuationHelper internal constructor(
  moduleInvalidated: AtomicBoolean,
  private val nativeDetectPunctuationModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?
) {
  constructor(
    nativeDetectPunctuationModel: (String?, String?, String, String?) -> HashMap<String, Any>?,
  ) : this(AtomicBoolean(false), nativeDetectPunctuationModel)

  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines(moduleInvalidated)

  companion object {
    /** Every call below holds a native lease on the engine for its duration. */
    internal fun addPunctuationOfflineOrThrow(instanceId: String, text: String): String {
      @Suppress("UNCHECKED_CAST")
      val raw = nativeAddPunctuationOffline(instanceId, text) as? HashMap<String, Any>
        ?: throw IllegalStateException("nativeAddPunctuationOffline returned null")
      val success = raw["success"] as? Boolean ?: false
      if (!success) {
        val err = raw["error"] as? String ?: "Punctuation failed"
        NativeFailures.throwIfOutOfMemory(raw, err)
        ProviderErrors.throwIfProviderFailure(raw)
        throw IllegalStateException(err)
      }
      return raw["text"] as? String ?: ""
    }

    /**
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map. The native side resolves everything first (a failure
     * leaves the old engine untouched), then re-inits the id in the engine registry and runs
     * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine
     * to end. Returns success with the model facts, or `code` (the punctuation code row of the
     * shared C++) and `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** Throws coded PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND when the id has no usable engine. */
    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeAddPunctuationOffline(
      instanceId: String,
      text: String,
    ): HashMap<String, Any>?

    /** Offline punctuate from text bufferId (no Kotlin full-string read). */
    @JvmStatic
    private external fun nativeAddPunctuationOfflineFromBuffer(
      instanceId: String,
      textInBufferId: String,
      textInputNormalization: String?,
    ): HashMap<String, Any>?

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  /** Throws a coded PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND when the id has no usable engine. */
  fun requireInstance(instanceId: String) = nativeCheckInstance(instanceId)

  fun detectPunctuationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    try {
      val result = nativeDetectPunctuationModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        promise.reject("PUNCTUATION_DETECT_FAILED", "Punctuation model detection returned null")
        return
      }
      val map = Arguments.createMap()
      map.putBoolean("success", result["success"] as? Boolean ?: false)
      val error = result["error"] as? String
      if (!error.isNullOrBlank()) map.putString("error", error)
      val mt = result["modelType"] as? String
      if (!mt.isNullOrBlank()) map.putString("modelType", mt)
      map.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
      val models = Arguments.createArray()
      @Suppress("UNCHECKED_CAST")
      val detected = result["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
      for (entry in detected) {
        val m = Arguments.createMap()
        m.putString("type", entry["type"] ?: "")
        m.putString("modelDir", entry["modelDir"] ?: "")
        models.pushMap(m)
      }
      map.putArray("detectedModels", models)
      val languages = result["languages"] as? ArrayList<*>
      if (!languages.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (entry in languages) {
          val value = entry as? String
          if (!value.isNullOrBlank()) arr.pushString(value)
        }
        map.putArray("languages", arr)
      }
      val q = result["quantization"] as? String
      if (!q.isNullOrBlank()) map.putString("quantization", q)
      val detSrc = result["detectionSources"] as? ArrayList<*>
      if (!detSrc.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (e in detSrc) {
          val s = e as? String
          if (!s.isNullOrBlank()) arr.pushString(s)
        }
        map.putArray("detectionSources", arr)
      }
      DetectPaths.putInto(map, result)
      promise.resolve(map)
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "Punctuation detection failed", e)
      promise.reject(
        "PUNCTUATION_DETECT_FAILED",
        "Punctuation model detection failed: ${e.message}",
        e
      )
    }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (punctuation/sherpa-onnx-punctuation-init.h: envelope, rows, kind, detect or validate),
   * re-inits the id in the engine registry and names the code of a failure (the punctuation code
   * row).
   */
  fun initializePunctuation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val raw = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (raw == null) {
        promise.reject(PunctuationErrorCodes.INIT_FAILED, "Punctuation init returned no result")
        return
      }
      if (raw["success"] as? Boolean != true) {
        ProviderErrors.rejectInitFailure(
          promise,
          raw["code"] as? String ?: PunctuationErrorCodes.INIT_FAILED,
          raw["error"] as? String ?: "Failed to initialize offline punctuation",
          ProviderErrors.reportOf(raw),
        )
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      out.putString("modelType", raw["modelType"] as? String ?: "")
      ProviderErrors.putExecutionProvider(out, raw)
      val arr = Arguments.createArray()
      for (model in raw["detectedModels"] as? List<*> ?: emptyList<Any>()) {
        val modelMap = model as? Map<*, *> ?: continue
        val w = Arguments.createMap()
        w.putString("type", modelMap["type"] as? String ?: "")
        w.putString("modelDir", modelMap["modelDir"] as? String ?: "")
        arr.pushMap(w)
      }
      out.putArray("detectedModels", arr)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "initializePunctuation", e)
      promise.reject(
        PunctuationErrorCodes.INIT_FAILED,
        "Failed to initialize offline punctuation: ${e.message}",
        e
      )
    }
  }

  fun punctuateOfflineTextBuffers(
    instanceId: String,
    textInBufferId: String,
    textOutBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    // The instance first (blank id, no usable engine: coded), then the buffers.
    try {
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    if (!textInBufferId.startsWith("txt_off_")) {
      promise.reject(
        TextErrorCodes.BUFFER_KIND_MISMATCH,
        "Expected offline text buffer (txt_off_*), got: $textInBufferId",
      )
      return
    }
    if (!textOutBufferId.startsWith("txt_off_")) {
      promise.reject(
        TextErrorCodes.BUFFER_KIND_MISMATCH,
        "Expected offline text buffer (txt_off_*), got: $textOutBufferId"
      )
      return
    }
    val outEntry = TextPipelineRegistry.getOffline(textOutBufferId)
    if (outEntry == null) {
      promise.reject(
        TextErrorCodes.BUFFER_NOT_FOUND,
        "Offline text buffer not found: $textOutBufferId"
      )
      return
    }
    if (outEntry.populated) {
      promise.reject(
        TextErrorCodes.ALREADY_POPULATED,
        "Output offline text buffer is already populated: $textOutBufferId"
      )
      return
    }
    val t0 = SystemClock.elapsedRealtime()
    val outText: String
    val lang: String
    try {
      @Suppress("UNCHECKED_CAST")
      val raw =
        nativeAddPunctuationOfflineFromBuffer(
          instanceId,
          textInBufferId,
          PunctuationTextInputNormalization.resolve(
            textInputNormalization,
            PunctuationTextInputNormalization.DEFAULT_MODE_OFFLINE,
          ),
        ) as? HashMap<String, Any>
          ?: throw IllegalStateException("nativeAddPunctuationOfflineFromBuffer returned null")
      val success = raw["success"] as? Boolean ?: false
      if (!success) {
        val err = raw["error"] as? String ?: "Punctuation failed"
        val providerCode = raw["errorCode"] as? String
        if (providerCode != null && ProviderErrors.isProviderFailedCode(providerCode)) {
          ProviderErrors.reject(promise, providerCode, err)
          return
        }
        // A failed engine run (the buffer and instance failures arrive coded, below).
        val code =
          if (NativeFailures.isOutOfMemory(raw)) {
            PunctuationErrorCodes.OUT_OF_MEMORY
          } else {
            PunctuationErrorCodes.PUNCTUATE_FAILED
          }
        promise.reject(code, err, null)
        return
      }
      outText = raw["text"] as? String ?: ""
      lang = raw["lang"] as? String ?: ""
    } catch (e: NativeCodedException) {
      // The text input buffer (TEXT_BUFFER_NOT_FOUND, TEXT_BUFFER_EMPTY) or a gone instance.
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "punctuateOfflineTextBuffers", e)
      promise.reject(
        PunctuationErrorCodes.PUNCTUATE_FAILED,
        e.message ?: "Punctuation failed",
        e
      )
      return
    }
    val t1 = SystemClock.elapsedRealtime()
    val ms = (t1 - t0).toDouble()
    try {
      outEntry.populate(
        outText,
        emptyArray(),
        longArrayOf(),
        longArrayOf(),
        lang,
        "",
        ""
      )
    } catch (e: IllegalStateException) {
      promise.reject(TextErrorCodes.ALREADY_POPULATED, e.message, e)
      return
    }
    val m = Arguments.createMap()
    m.putDouble("processingTimeMs", ms)
    promise.resolve(m)
  }

  fun punctuateOfflineString(
    instanceId: String,
    plain: String,
    textOutBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    try {
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    if (!textOutBufferId.startsWith("txt_off_")) {
      promise.reject(
        TextErrorCodes.BUFFER_KIND_MISMATCH,
        "Expected offline text buffer (txt_off_*), got: $textOutBufferId"
      )
      return
    }
    val outEntry = TextPipelineRegistry.getOffline(textOutBufferId)
    if (outEntry == null) {
      promise.reject(
        TextErrorCodes.BUFFER_NOT_FOUND,
        "Offline text buffer not found: $textOutBufferId"
      )
      return
    }
    if (outEntry.populated) {
      promise.reject(
        TextErrorCodes.ALREADY_POPULATED,
        "Output offline text buffer is already populated: $textOutBufferId"
      )
      return
    }
    val normalizedPlain =
      PunctuationTextInputNormalization.normalize(
        plain,
        textInputNormalization,
        PunctuationTextInputNormalization.DEFAULT_MODE_OFFLINE,
      )
    val t0 = SystemClock.elapsedRealtime()
    val outText: String
    try {
      outText = addPunctuationOfflineOrThrow(instanceId, normalizedPlain)
    } catch (e: NativeCodedException) {
      // A gone instance (destroyed or re-initialized since the check).
      rejectCoded(promise, e)
      return
    } catch (e: NativeOutOfMemoryException) {
      Log.e("SherpaOnnxPunct", "punctuateOfflineString OOM (native): ${e.message}", e)
      promise.reject(
        PunctuationErrorCodes.OUT_OF_MEMORY,
        OfflineOomError.message("punctuation", e.message),
        e
      )
      return
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "punctuateOfflineString", e)
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(
        PunctuationErrorCodes.PUNCTUATE_FAILED,
        e.message ?: "Punctuation failed",
        e
      )
      return
    }
    val t1 = SystemClock.elapsedRealtime()
    val ms = (t1 - t0).toDouble()
    try {
      outEntry.populate(
        outText,
        emptyArray(),
        longArrayOf(),
        longArrayOf(),
        "",
        "",
        ""
      )
    } catch (e: IllegalStateException) {
      promise.reject(TextErrorCodes.ALREADY_POPULATED, e.message, e)
      return
    }
    val m = Arguments.createMap()
    m.putDouble("processingTimeMs", ms)
    promise.resolve(m)
  }

  fun destroyPunctuation(
    instanceId: String,
    promise: Promise
  ) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(PunctuationErrorCodes.DESTROY_FAILED, "Failed to release punctuation resources", e)
    }
  }
}
