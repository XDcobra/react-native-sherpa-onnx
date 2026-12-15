package com.sherpaonnx.tts.service

import android.os.Handler
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.tts.core.TtsErrorCodes
import com.sherpaonnx.tts.nativeapi.TtsNative

/**
 * TTS init and param update: converters only. The shared C++ checks the instance id, resolves the
 * options (`sherpa-onnx-tts-init.h`: defaults, rows, model detection with the quantization, the
 * lexicon mechanisms, acceptsText), re-inits the id in the engine registry (release before load)
 * and names the code of a failure (the TTS code row). Both calls block for the whole model load,
 * so the caller runs them off the module thread, serialized per instance with destroy (see
 * SherpaOnnxModule.runOffModuleThread).
 *
 * [stopPipeline] stops the live pipeline of an instance; native runs it as the quiesce step of an
 * init, before it waits for the uses of the old engine to end. updateTtsParams never stops a
 * pipeline: while one runs on the instance it rejects at once with TTS_INSTANCE_BUSY
 * ([isPipelineRunning]); while a synthesis runs it waits the bounded drain, then answers busy.
 */
internal class TtsInitializationService(
  private val mainHandler: Handler,
  private val stopPipeline: (instanceId: String) -> Unit,
  /** True while a live pipeline runs on the instance (an update is refused then). */
  private val isPipelineRunning: (instanceId: String) -> Boolean,
) {
  private fun resolveOnUiThread(promise: Promise, result: WritableMap) {
    mainHandler.post { promise.resolve(result) }
  }

  private fun rejectOnUiThread(promise: Promise, code: String, message: String, throwable: Throwable? = null) {
    mainHandler.post {
      if (throwable != null) promise.reject(code, message, throwable) else promise.reject(code, message)
    }
  }

  /** The native result of an init or update on the promise (on the UI thread). */
  private fun settle(promise: Promise, raw: HashMap<String, Any>?, fallbackMessage: String) {
    if (raw == null) {
      rejectOnUiThread(promise, TtsErrorCodes.INIT_FAILED, "$fallbackMessage: native call returned null")
      return
    }
    if (raw["success"] as? Boolean != true) {
      val code = raw["code"] as? String ?: TtsErrorCodes.INIT_FAILED
      val message = raw["error"] as? String ?: fallbackMessage
      Log.e("SherpaOnnxTts", "[SherpaOnnx:init] tts reject $code: $message")
      mainHandler.post { ProviderErrors.rejectInitFailure(promise, code, message, ProviderErrors.reportOf(raw)) }
      return
    }
    val modelsArray = Arguments.createArray()
    (raw["detectedModels"] as? List<*>)?.forEach { modelObj ->
      val model = modelObj as? Map<*, *> ?: return@forEach
      val modelMap = Arguments.createMap()
      modelMap.putString("type", model["type"] as? String ?: "")
      modelMap.putString("modelDir", model["modelDir"] as? String ?: "")
      modelsArray.pushMap(modelMap)
    }
    val resultMap = Arguments.createMap()
    resultMap.putBoolean("success", true)
    ProviderErrors.putExecutionProvider(resultMap, raw)
    resultMap.putArray("detectedModels", modelsArray)
    resultMap.putInt("sampleRate", (raw["sampleRate"] as? Number)?.toInt() ?: 0)
    resultMap.putInt("numSpeakers", (raw["numSpeakers"] as? Number)?.toInt() ?: 0)
    resultMap.putBoolean("acceptsText", raw["acceptsText"] as? Boolean ?: true)
    resolveOnUiThread(promise, resultMap)
  }

  fun initializeTts(instanceId: String, options: ReadableMap, promise: Promise) {
    try {
      val optionMap = typedOptionMap(options, setOf("modelPaths"))
      val modelPaths = options
        .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
        ?.getMap("modelPaths")
        ?.let { typedOptionMap(it) }
      val raw = TtsNative.nativeInitialize(instanceId, optionMap, modelPaths, Runnable { stopPipeline(instanceId) })
      settle(promise, raw, "Failed to initialize TTS")
    } catch (e: OutOfMemoryError) {
      // Not an Exception: without this branch the init promise never settles.
      Log.e("SherpaOnnxTts", "[SherpaOnnx:init] tts Create branch=reject OOM", e)
      rejectOnUiThread(
        promise,
        TtsErrorCodes.OUT_OF_MEMORY,
        "Not enough memory to load the TTS model. Free memory or use a smaller model.",
        e,
      )
    } catch (e: Throwable) {
      Log.e("SherpaOnnxTts", "[SherpaOnnx:init] tts Create branch=reject ${e.message}", e)
      rejectOnUiThread(promise, TtsErrorCodes.INIT_FAILED, "Failed to initialize TTS: ${e.message}", e)
    }
  }

  /**
   * NaN (what the TS facade sends for "unchanged") and null (cleared) cross as typed numbers; absent clears.
   * Native answers TTS_INSTANCE_BUSY at once while a live pipeline runs on the instance.
   */
  fun updateTtsParams(
    instanceId: String,
    noiseScale: Double?,
    noiseScaleW: Double?,
    lengthScale: Double?,
    promise: Promise,
  ) {
    try {
      val overrides = HashMap<String, Any>()
      noiseScale?.let { overrides["noiseScale"] = it }
      noiseScaleW?.let { overrides["noiseScaleW"] = it }
      lengthScale?.let { overrides["lengthScale"] = it }
      val raw = TtsNative.nativeUpdateParams(instanceId, overrides, isPipelineRunning(instanceId))
      settle(promise, raw, "Failed to update TTS params")
    } catch (e: OutOfMemoryError) {
      Log.e("SherpaOnnxTts", "tts update OOM", e)
      rejectOnUiThread(promise, TtsErrorCodes.OUT_OF_MEMORY, "Not enough memory to load the TTS model.", e)
    } catch (e: Throwable) {
      Log.e("SherpaOnnxTts", "tts update failed: ${e.message}", e)
      rejectOnUiThread(promise, TtsErrorCodes.INIT_FAILED, "Failed to update TTS params: ${e.message}", e)
    }
  }
}
