package com.sherpaonnx.tts.service

import com.sherpaonnx.bridge.JniWritables
import android.util.Log
import com.facebook.react.bridge.Promise
import com.sherpaonnx.SherpaOnnxModule
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.tts.core.TtsErrorCodes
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
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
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
      promise.resolve(JniWritables.soValueMap(result, "TTS_DETECT_FAILED"))
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(TtsErrorCodes.OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      Log.e("SherpaOnnx", "TTS_DETECT_FAILED: TTS model detection failed: ${e.message}", e)
      promise.reject("TTS_DETECT_FAILED", "TTS model detection failed: ${e.message}", e)
    }
  }
}
