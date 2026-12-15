package com.sherpaonnx.stt.facade

import com.sherpaonnx.errors.ProviderErrors
import android.content.Context
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.core.SttOutOfMemoryException
import com.sherpaonnx.stt.core.SttPathResolver
import com.sherpaonnx.stt.core.typedModelOptionsBlock
import com.sherpaonnx.text.pipeline.TextErrorCodes
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.concurrent.atomic.AtomicBoolean

internal class SherpaOnnxSttHelper(
  moduleInvalidated: AtomicBoolean,
  private val context: Context,
  private val logTag: String
) {

  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  val livePipelines = InstancePipelines(moduleInvalidated)

  private val pathResolver = SttPathResolver(context)

  /** Throws a coded STT_INVALID_ARGUMENT / STT_INSTANCE_NOT_FOUND when the id has no usable engine. */
  fun requireInstance(instanceId: String) = nativeCheckInstance(instanceId)

  /**
   * A converter only: the shared C++ checks the id, resolves the options (stt/sherpa-onnx-stt-init.h:
   * envelope, rows, model options, detect or validate), re-inits the id in the engine registry and
   * names the code of a failure (the STT code row). Only a content URI is turned into a file here.
   * Runs on the instance runner of the module (a create queues behind the earlier calls of its
   * instance, as the streaming one and iOS do), not on a thread of its own.
   */
  fun initializeStt(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    // The id rule first (the same as the shared C++): before a content URI is turned into a file.
    if (instanceId.isBlank()) {
      promise.reject(SttErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val optionMap = typedOptionMap(options, INIT_SKIP_KEYS)
    try {
      resolveUriOptions(optionMap, SttErrorCodes.INIT_FAILED)
    } catch (e: UriResolveException) {
      Log.e(logTag, e.message ?: "path could not be resolved", e)
      promise.reject(e.code, e.message, e)
      return
    }
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    // Typed per-model option blocks (String / Double / Boolean); the shared C++ parses them.
    val modelOptions = options
      .takeIf { it.hasKey("modelOptions") && it.getType("modelOptions") == ReadableType.Map }
      ?.getMap("modelOptions")
    val whisper = typedModelOptionsBlock(modelOptions?.blockOrNull("whisper"))
    val senseVoice = typedModelOptionsBlock(modelOptions?.blockOrNull("senseVoice"))
    val canary = typedModelOptionsBlock(modelOptions?.blockOrNull("canary"))
    val funasr = typedModelOptionsBlock(modelOptions?.blockOrNull("funasrNano"))
    val qwen3 = typedModelOptionsBlock(modelOptions?.blockOrNull("qwen3Asr"))
    val cohere = typedModelOptionsBlock(modelOptions?.blockOrNull("cohereTranscribe"))

    try {
      Log.i(logTag, "[SherpaOnnx:init] stt Create start")
      @Suppress("UNCHECKED_CAST")
      val raw = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        whisper,
        senseVoice,
        canary,
        funasr,
        qwen3,
        cohere,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (raw == null) {
        promise.reject(SttErrorCodes.INIT_FAILED, "STT init returned no result")
        return
      }
      if (raw["success"] as? Boolean != true) {
        val err = raw["error"] as? String ?: "STT init failed"
        Log.e(logTag, "[SherpaOnnx:init] stt Create branch=reject $err")
        ProviderErrors.rejectInitFailure(
          promise,
          raw["code"] as? String ?: SttErrorCodes.INIT_FAILED,
          err,
          ProviderErrors.reportOf(raw),
        )
        return
      }
      Log.i(logTag, "[SherpaOnnx:init] stt Create ok")
      val resultMap = Arguments.createMap()
      resultMap.putBoolean("success", true)
      resultMap.putString("executionProvider", ProviderErrors.executionProviderOf(raw))
      ProviderErrors.putProviderAttempts(resultMap, ProviderErrors.reportOf(raw))
      resultMap.putString("modelType", raw["modelType"] as? String ?: "")
      resultMap.putString("decodingMethod", raw["decodingMethod"] as? String ?: "")
      val detectedModelsArray = Arguments.createArray()
      for (model in raw["detectedModels"] as? List<*> ?: emptyList<Any>()) {
        val modelMap = model as? Map<*, *> ?: continue
        val modelResultMap = Arguments.createMap()
        modelResultMap.putString("type", modelMap["type"] as? String ?: "")
        modelResultMap.putString("modelDir", modelMap["modelDir"] as? String ?: "")
        detectedModelsArray.pushMap(modelResultMap)
      }
      resultMap.putArray("detectedModels", detectedModelsArray)
      promise.resolve(resultMap)
    } catch (e: Exception) {
      val errorMsg = "Exception creating recognizer: ${e.message ?: e.javaClass.simpleName}"
      Log.e(logTag, "[SherpaOnnx:init] stt Create branch=reject $errorMsg", e)
      promise.reject(SttErrorCodes.INIT_FAILED, errorMsg, e)
    }
  }

  private fun ReadableMap.blockOrNull(name: String): ReadableMap? =
    if (hasKey(name) && getType(name) == ReadableType.Map) getMap(name) else null

  private class UriResolveException(val code: String, message: String, cause: Throwable) :
    Exception(message, cause)

  /**
   * Turns the content URIs of the file options into files (the one Android-only step): a path
   * that is already a file path is kept as it is. Blank values stay blank for the shared C++.
   */
  private fun resolveUriOptions(options: HashMap<String, Any>, failureCode: String) {
    fun resolve(key: String, defaultMessage: String, block: (String) -> String) {
      val value = (options[key] as? String)?.trim().orEmpty()
      if (value.isEmpty()) return
      try {
        options[key] = block(value)
      } catch (e: Exception) {
        throw UriResolveException(failureCode, e.message ?: defaultMessage, e)
      }
    }
    resolve("hotwordsFile", "Hotwords file could not be resolved") { pathResolver.resolveHotwordsPath(it) }
    resolve("ruleFsts", "Rule FST path(s) could not be resolved") { pathResolver.resolveFilePaths(it, "stt_rule_fst") }
    resolve("ruleFars", "Rule FAR path(s) could not be resolved") { pathResolver.resolveFilePaths(it, "stt_rule_far") }
    resolve("bpeVocab", "BPE vocab could not be resolved") { pathResolver.resolveContentUriToFile(it, "stt_bpe_vocab") }
  }

  fun transcribe(instanceId: String, bufferId: String, textOutBufferId: String, promise: Promise) {
    try {
      // The instance first (blank id, no usable engine: coded), then the one shared preflight.
      nativeCheckInstance(instanceId)
      // One shared preflight (kind, existence, not empty), the same on both platforms.
      OfflineRun.preflight(OfflineRun.STT, bufferId)
      val textEntry = TextPipelineRegistry.getOffline(textOutBufferId)
      if (textEntry == null) {
        promise.reject(SttErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $textOutBufferId")
        return
      }
      if (textEntry.populated) {
        promise.reject(TextErrorCodes.ALREADY_POPULATED, "Text buffer already populated: $textOutBufferId")
        return
      }
      // The run holds a native lease on the engine from the buffer read to the result.
      val result = transcribeFromBuffer(instanceId, bufferId)
      try {
        textEntry.populate(
          text = result.text,
          tokens = result.tokens,
          timestampsUs = result.timestampsUs,
          durationsUs = result.durationsUs,
          lang = result.lang,
          emotion = result.emotion,
          event = result.event
        )
      } catch (e: Exception) {
        // Filled by someone else while this run transcribed (as on iOS).
        if (!textEntry.populated) throw e
        promise.reject(TextErrorCodes.ALREADY_POPULATED, "Text buffer already populated: $textOutBufferId", e)
        return
      }
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      // The audio buffer itself failed (missing, file changed in place, bad range).
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(logTag, "transcribe OOM", e)
      promise.reject(
        SttErrorCodes.STT_OUT_OF_MEMORY,
        OfflineOomError.message("speech-to-text"),
        e
      )
    } catch (e: SttOutOfMemoryException) {
      Log.e(logTag, "transcribe OOM (native): ${e.message}", e)
      promise.reject(
        SttErrorCodes.STT_OUT_OF_MEMORY,
        OfflineOomError.message("speech-to-text"),
        e
      )
    } catch (e: Exception) {
      val message = e.message?.takeIf { it.isNotBlank() } ?: "Failed to transcribe from audio buffer"
      Log.e(logTag, "transcribe error: $message", e)
      // An engine run that failed off cpu: STT_PROVIDER_FAILED (the native wrapper names it).
      if (!ProviderErrors.rejectIfProviderFailure(promise, e)) {
        promise.reject(SttErrorCodes.TRANSCRIBE_FAILED, message, e)
      }
    }
  }

  private fun transcribeFromBuffer(instanceId: String, bufferId: String): TranscribeResult {
    @Suppress("UNCHECKED_CAST")
    val raw = nativeTranscribeFromBuffer(instanceId, bufferId, -1, -1) as? HashMap<String, Any>
      ?: throw IllegalStateException("nativeTranscribeFromBuffer returned null")
    return transcribeResultFromMap(raw)
  }

  /** Used by offline-live pipeline worker. */
  fun transcribeSamplesInternal(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): TranscribeResult {
    @Suppress("UNCHECKED_CAST")
    val raw = nativeTranscribeSamples(instanceId, samples, sampleRate) as? HashMap<String, Any>
      ?: throw IllegalStateException("nativeTranscribeSamples returned null")
    return transcribeResultFromMap(raw)
  }

  private fun transcribeResultFromMap(raw: HashMap<String, Any>): TranscribeResult {
    val ok = raw["success"] as? Boolean ?: false
    if (!ok) {
      val message = raw["error"] as? String ?: "Recognition failed"
      if (raw["errorCode"] == SttErrorCodes.STT_OUT_OF_MEMORY) {
        throw SttOutOfMemoryException(message)
      }
      ProviderErrors.throwIfProviderFailure(raw)
      throw IllegalStateException(message)
    }
    @Suppress("UNCHECKED_CAST")
    val tokenList = raw["tokens"] as? ArrayList<*>
    val tokens = tokenList?.map { it?.toString().orEmpty() }?.toTypedArray() ?: emptyArray()
    val timestampsUs = raw["timestampsUs"] as? LongArray ?: longArrayOf()
    val durationsUs = raw["durationsUs"] as? LongArray ?: longArrayOf()
    return TranscribeResult(
      text = raw["text"] as? String ?: "",
      tokens = tokens,
      timestampsUs = timestampsUs,
      durationsUs = durationsUs,
      lang = raw["lang"] as? String ?: "",
      emotion = raw["emotion"] as? String ?: "",
      event = raw["event"] as? String ?: "",
    )
  }

  data class TranscribeResult(
    val text: String,
    val tokens: Array<String>,
    /** Token start times / durations in µs. */
    val timestampsUs: LongArray,
    val durationsUs: LongArray,
    val lang: String,
    val emotion: String,
    val event: String,
  )

  /**
   * The setConfig options as the caller sent them (typed; the shared C++ applies the same scalar
   * rules as the init rows); only a content URI is turned into a file here.
   */
  fun setSttConfig(instanceId: String, options: ReadableMap, promise: Promise) {
    try {
      // The instance first (blank id, no usable engine: coded).
      nativeCheckInstance(instanceId)
      val optionMap = typedOptionMap(options)
      try {
        resolveUriOptions(optionMap, SttErrorCodes.CONFIG_FAILED)
      } catch (e: UriResolveException) {
        promise.reject(e.code, e.message, e)
        return
      }
      @Suppress("UNCHECKED_CAST")
      val raw = nativeSetConfig(instanceId, optionMap) as? HashMap<String, Any>
      val ok = raw?.get("success") as? Boolean ?: false
      if (!ok) {
        promise.reject(SttErrorCodes.CONFIG_FAILED, raw?.get("error") as? String ?: "Failed to set STT config")
        return
      }
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      val message = e.message?.takeIf { it.isNotBlank() } ?: "Failed to set STT config"
      Log.e(logTag, "setSttConfig error: $message", e)
      promise.reject(SttErrorCodes.CONFIG_FAILED, message, e)
    }
  }

  fun destroyStt(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(SttErrorCodes.DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  companion object {
    /** Keys of the init options the typed option map leaves out (they travel as their own maps). */
    private val INIT_SKIP_KEYS = setOf("modelPaths", "modelOptions")

    /**
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map, the six blocks the per-model options. The native side
     * resolves everything first (a failure leaves the old engine untouched), then re-inits the id
     * in the engine registry and runs `quiesce` (stop the live pipeline of the id) before it
     * waits for the uses of the old engine to end. Returns success with the model facts, or
     * `code` (the STT code row of the shared C++) and `error`, with the provider fields.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      whisper: HashMap<String, Any>?,
      senseVoice: HashMap<String, Any>?,
      canary: HashMap<String, Any>?,
      funasr: HashMap<String, Any>?,
      qwen3: HashMap<String, Any>?,
      cohere: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    // Every call below holds a native lease on the engine for its duration and throws a coded
    // STT_INVALID_ARGUMENT / STT_INSTANCE_NOT_FOUND when the id has no usable engine.
    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeTranscribeSamples(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    /** The whole offline run under one lease. */
    @JvmStatic
    private external fun nativeTranscribeFromBuffer(
      instanceId: String,
      bufferId: String,
      startSample: Int,
      endSampleExclusive: Int,
    ): HashMap<String, Any>?

    /** setConfig with the caller's typed options; { success, error } for a failed apply. */
    @JvmStatic
    private external fun nativeSetConfig(
      instanceId: String,
      options: HashMap<String, Any>,
    ): HashMap<String, Any>?

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
