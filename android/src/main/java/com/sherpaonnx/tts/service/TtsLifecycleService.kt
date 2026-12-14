package com.sherpaonnx.tts.service

import com.sherpaonnx.detect.DetectPaths
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.sherpaonnx.SherpaOnnxModule
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.tts.nativeapi.TtsNative

/**
 * Engine lifecycle, metadata and catalog helpers. The engine registry lives in native code (one
 * lease registry for batch, streaming and live use); nothing about an instance is kept here.
 */
internal class TtsLifecycleService(
  private val nativeDetectTtsModel: (String, String?, String?, String?) -> HashMap<String, Any>?,
  /** Stops the live pipeline of an instance (the quiesce step of a destroy). */
  private val stopPipeline: (String) -> Unit,
  private val stopAllPipelines: () -> Unit,
) {
  /**
   * Releases all engine instances. Call from the native module's onCatalystInstanceDestroy().
   */
  fun shutdown() {
    stopAllPipelines()
    TtsNative.nativeShutdownAll()
  }

  /** One leased native read of the engine of the id; the coded failure of a blank or unusable id is the rejection. */
  private fun queryInfo(instanceId: String, key: String, what: String, promise: Promise) {
    try {
      val info = TtsNative.nativeInstanceInfo(instanceId)
      if (info == null) {
        promise.reject("TTS_QUERY_FAILED", "Failed to get $what: native call returned null")
        return
      }
      promise.resolve((info[key] as Number).toDouble())
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e("SherpaOnnxTts", "TTS_QUERY_FAILED: Failed to get $what", e)
      promise.reject("TTS_QUERY_FAILED", "Failed to get $what", e)
    }
  }

  fun getTtsSampleRate(instanceId: String, promise: Promise) =
    queryInfo(instanceId, "sampleRate", "sample rate", promise)

  fun getTtsNumSpeakers(instanceId: String, promise: Promise) =
    queryInfo(instanceId, "numSpeakers", "number of speakers", promise)

  /** An unknown id resolves; a coded native failure (blank id, busy init) is the rejection. */
  fun destroyTts(instanceId: String, promise: Promise) {
    try {
      TtsNative.nativeUnload(instanceId, Runnable { stopPipeline(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e("SherpaOnnxTts", "TTS_DESTROY_FAILED: Failed to release TTS resources", e)
      promise.reject("TTS_DESTROY_FAILED", "Failed to release TTS resources", e)
    }
  }

  /**
   * Detect TTS model type and structure without initializing the engine.
   * Mirrors [SherpaOnnxModule.detectTtsModel] for delegation from facades.
   */
  fun detectTtsModel(modelDir: String, assetName: String?, modelType: String?, quantization: String?, promise: Promise) {
    try {
      val result = nativeDetectTtsModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        Log.e("SherpaOnnx", "TTS_DETECT_FAILED: TTS model detection returned null")
        promise.reject("TTS_DETECT_FAILED", "TTS model detection returned null")
        return
      }
      val success = result["success"] as? Boolean ?: false
      val detectedModels = result["detectedModels"] as? ArrayList<*>
        ?: arrayListOf<HashMap<String, String>>()
      val modelTypeStr = result["modelType"] as? String
      val resultMap = Arguments.createMap()
      resultMap.putBoolean("success", success)
      val modelsArray = Arguments.createArray()
      for (model in detectedModels) {
        val modelMap = model as? HashMap<*, *>
        if (modelMap != null) {
          val entry = Arguments.createMap()
          entry.putString("type", modelMap["type"] as? String ?: "")
          entry.putString("modelDir", modelMap["modelDir"] as? String ?: "")
          modelsArray.pushMap(entry)
        }
      }
      resultMap.putArray("detectedModels", modelsArray)
      if (modelTypeStr != null) {
        resultMap.putString("modelType", modelTypeStr)
      }
      DetectPaths.putInto(resultMap, result)
      if (!success) {
        val error = result["error"] as? String
        if (!error.isNullOrBlank()) {
          resultMap.putString("error", error)
        }
      }
      val lexiconLanguages = result["lexiconLanguages"] as? ArrayList<*>
      if (!lexiconLanguages.isNullOrEmpty()) {
        val lexiconArray = Arguments.createArray()
        for (entry in lexiconLanguages) {
          if (entry is HashMap<*, *>) {
            val map = Arguments.createMap()
            map.putString("id", entry["id"] as? String ?: "")
            map.putString("path", entry["path"] as? String ?: "")
            lexiconArray.pushMap(map)
          }
        }
        resultMap.putArray("lexiconLanguages", lexiconArray)
      }
      val derivedLangs = result["languages"] as? ArrayList<*>
      SherpaOnnxModule.publicLanguageRowsToWritableArray(derivedLangs)?.let { langs ->
        resultMap.putArray("languages", langs)
      }
      val q = result["quantization"] as? String
      if (!q.isNullOrBlank()) {
        resultMap.putString("quantization", q)
      }
      val st = result["sizeTier"] as? String
      if (!st.isNullOrBlank()) {
        resultMap.putString("sizeTier", st)
      }
      (result["numSpeakers"] as? Number)?.toInt()?.takeIf { it >= 0 }?.let {
        resultMap.putInt("numSpeakers", it)
      }
      val detectionSources = result["detectionSources"] as? ArrayList<*>
      if (!detectionSources.isNullOrEmpty()) {
        val srcArr = Arguments.createArray()
        for (c in detectionSources) {
          (c as? String)?.let { srcArr.pushString(it) }
        }
        resultMap.putArray("detectionSources", srcArr)
      }
      promise.resolve(resultMap)
    } catch (e: Exception) {
      Log.e("SherpaOnnx", "TTS_DETECT_FAILED: TTS model detection failed: ${e.message}", e)
      promise.reject("TTS_DETECT_FAILED", "TTS model detection failed: ${e.message}", e)
    }
  }
}
