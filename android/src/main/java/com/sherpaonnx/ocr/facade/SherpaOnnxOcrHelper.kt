package com.sherpaonnx.ocr.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.SherpaOnnxModule
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.ocr.OcrNative
import com.sherpaonnx.ocr.core.OcrErrorCodes
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import com.facebook.react.bridge.ReadableType

class SherpaOnnxOcrHelper(
  private val emitProgress: (
    operationId: String,
    done: Int,
    total: Int,
    phase: String,
    frameIndex: Int,
    frameCount: Int,
  ) -> Unit,
) {
  companion object {
    private const val TAG = "SherpaOnnx:ocr"
  }

  /**
   * A recognize between its start on the module thread and the moment it reaches the head of its
   * instance's run queue: it holds the native handle (run registration, engine lease, cancel
   * registration) and its promise. Exactly one of three things claims it: the run starting
   * ([ocrRecognize]), a quiesce or cancel that rejects it at once ([rejectQueued]), or the module
   * shutting down ([dropRecognize]).
   */
  class PendingRecognize internal constructor(
    internal val instanceId: String,
    internal val operationId: String,
    internal val handle: Long,
    internal val promise: Promise,
  ) {
    private val claimed = java.util.concurrent.atomic.AtomicBoolean(false)
    internal fun claim(): Boolean = claimed.compareAndSet(false, true)
  }

  private val pendingRecognizes = java.util.Collections.synchronizedSet(LinkedHashSet<PendingRecognize>())

  /**
   * Rejects the queued (not yet started) recognizes of [instanceId] and/or [operationId] with
   * OCR_CANCELLED at once and frees their handles, so a destroy, a re-init or a cancel does not
   * leave them holding a lease until they reach the head of the queue.
   */
  private fun rejectQueued(instanceId: String?, operationId: String?) {
    val targets = synchronized(pendingRecognizes) {
      pendingRecognizes.filter {
        (instanceId != null && it.instanceId == instanceId) ||
          (operationId != null && operationId.isNotEmpty() && it.operationId == operationId)
      }
    }
    for (pending in targets) {
      if (!pending.claim()) continue
      pendingRecognizes.remove(pending)
      OcrNative.nativeEndRecognize(pending.handle)
      pending.promise.reject(OcrErrorCodes.CANCELLED, "OCR recognize was cancelled")
    }
  }

  /**
   * The quiesce step of a re-init or a destroy (template v2.5): the running recognizes of the
   * instance are stopped natively (they reject OCR_CANCELLED) and the queued ones reject at once.
   */
  private fun stopRuns(instanceId: String) {
    OcrNative.nativeStopRuns(instanceId)
    rejectQueued(instanceId, null)
  }

  /** Module shutdown: stops every run, then releases every idle engine. */
  fun shutdown() {
    // Queued recognizes hold a lease through their handle: reject them and free the handles first,
    // so the shutdown's drain does not wait for runs that never start.
    val ids = synchronized(pendingRecognizes) { pendingRecognizes.map { it.instanceId }.toSet() }
    ids.forEach { rejectQueued(it, null) }
    OcrNative.nativeShutdownAll()
  }

  fun detectOcrModel(
    modelDir: String,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    try {
      val raw = OcrNative.nativeDetect(modelDir, modelType, quantization)
        ?: run {
          promise.reject(OcrErrorCodes.DETECT_FAILED, "detectOcrModel returned null")
          return
        }
      promise.resolve(detectMapToWritable(raw))
    } catch (e: Exception) {
      Log.e(TAG, "detectOcrModel failed", e)
      promise.reject(OcrErrorCodes.DETECT_FAILED, e.message, e)
    }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (ocr/sherpa-onnx-ocr-init.h: envelope, rows, family, detect or validate), re-inits the id in
   * the engine registry and names the code of a failure (the OCR code row).
   */
  fun initializeOcr(instanceId: String, options: ReadableMap, promise: Promise) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = OcrNative.nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { stopRuns(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(OcrErrorCodes.INIT_FAILED, "OCR initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message = (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "OCR init failed"
        Log.e(TAG, "initializeOcr failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: OcrErrorCodes.INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      val family = (result["modelType"] as? String).orEmpty()
      Log.i(TAG, "initialized instance=$instanceId type=$family")
      val out = Arguments.createMap()
      out.putString("instanceId", instanceId)
      out.putString("modelType", family)
      ProviderErrors.putExecutionProvider(out, result)
      val tasks = Arguments.createArray()
      (result["tasks"] as? List<*>)?.forEach { item ->
        if (item is String) tasks.pushString(item)
      }
      out.putArray("tasks", tasks)
      val granularities = Arguments.createArray()
      (result["granularities"] as? List<*>)?.forEach { item ->
        if (item is String) granularities.pushString(item)
      }
      out.putArray("granularities", granularities)
      out.putBoolean("supportsCrop", (result["supportsCrop"] as? Boolean) ?: true)
      out.putBoolean("producesElements", (result["producesElements"] as? Boolean) ?: false)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(TAG, "initializeOcr failed", e)
      promise.reject(OcrErrorCodes.INIT_FAILED, "OCR init failed: ${e.message}", e)
    }
  }

  fun destroyOcr(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), stops its recognize runs and
      // releases the engine when its last running use ends. Never waits, never busy.
      OcrNative.nativeUnload(instanceId, Runnable { stopRuns(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.w(TAG, "destroyOcr native error: ${e.message}")
      promise.reject(OcrErrorCodes.DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  fun cancelOcrRecognize(operationId: String, promise: Promise) {
    try {
      com.sherpaonnx.cancel.NativeCancel.cancel(operationId)
      // A recognize still queued behind other runs of its instance rejects now, not at the head.
      rejectQueued(null, operationId.trim())
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject(OcrErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  /**
   * Starts a recognize on the module thread, in call order: the run registration, the engine lease
   * and the cancel registration (native; an earlier cancel of the operation id is dropped).
   * Returns the pending run for [ocrRecognize] (or [dropRecognize] when the run never starts);
   * rejects with the coded error and returns null when the id has no usable engine.
   */
  fun beginRecognize(instanceId: String, options: ReadableMap?, promise: Promise): PendingRecognize? {
    val operationId =
      options?.takeIf { it.hasKey("operationId") && !it.isNull("operationId") }
        ?.getString("operationId")
        ?.trim()
        .orEmpty()
    return try {
      val handle = OcrNative.nativeBeginRecognize(instanceId, operationId)
      PendingRecognize(instanceId, operationId, handle, promise).also { pendingRecognizes.add(it) }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      null
    } catch (e: Exception) {
      promise.reject(OcrErrorCodes.RECOGNIZE_FAILED, e.message, e)
      null
    }
  }

  /**
   * Frees the handle of a recognize that never started (the module shut down while it was queued, or
   * it was never queued). A recognize that a quiesce or cancel already rejected is left alone.
   */
  fun dropRecognize(pending: PendingRecognize) {
    if (!pending.claim()) return
    pendingRecognizes.remove(pending)
    OcrNative.nativeEndRecognize(pending.handle)
  }

  fun ocrRecognize(
    pending: PendingRecognize,
    imageBufferId: String,
    textOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // Already rejected (cancelled while queued) or dropped: nothing left to run.
    if (!pending.claim()) return
    pendingRecognizes.remove(pending)
    val handle = pending.handle
    // The native call consumes the handle; until then every early return frees it.
    var handleLive = true
    try {
      recognizeWith(handle, imageBufferId, textOutBufferId, options, promise) { handleLive = false }
    } finally {
      if (handleLive) OcrNative.nativeEndRecognize(handle)
    }
  }

  private inline fun recognizeWith(
    handle: Long,
    imageBufferId: String,
    textOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
    consumed: () -> Unit,
  ) {
    val textEntry = TextPipelineRegistry.getOffline(textOutBufferId)
    if (textEntry == null) {
      promise.reject(
        OcrErrorCodes.INVALID_ARGUMENT,
        "Offline text buffer not found: $textOutBufferId",
      )
      return
    }
    if (textEntry.populated) {
      promise.reject(
        OcrErrorCodes.ALREADY_POPULATED,
        "Text buffer already populated: $textOutBufferId",
      )
      return
    }

    val operationId =
      options?.takeIf { it.hasKey("operationId") && !it.isNull("operationId") }
        ?.getString("operationId")
        ?.trim()
        .orEmpty()
    val granularity =
      options?.takeIf { it.hasKey("granularity") && !it.isNull("granularity") }
        ?.getString("granularity")
        ?: "line"
    val frameIndices = readFrameIndices(options)
    val progressMinIntervalMs =
      options
        ?.takeIf { it.hasKey("progressMinIntervalMs") && !it.isNull("progressMinIntervalMs") }
        ?.getDouble("progressMinIntervalMs")
        ?.toInt()
        ?.coerceAtLeast(0)
        ?: 200
    val recognizeSpec =
      options
        ?.takeIf { it.hasKey("recognizeSpec") && !it.isNull("recognizeSpec") }
        ?.getString("recognizeSpec")
    val readingDirection =
      options
        ?.takeIf { it.hasKey("readingDirection") && !it.isNull("readingDirection") }
        ?.getString("readingDirection")

    if (operationId.isNotEmpty()) {
      OcrNative.registerProgressListener(operationId) { opId, done, total, phase, frameIndex, frameCount ->
        emitProgress(opId, done, total, phase, frameIndex, frameCount)
      }
    }

    try {
      val raw =
        OcrNative.nativeRecognize(
          handle.also { consumed() },
          imageBufferId,
          frameIndices,
          granularity,
          operationId.ifEmpty { null },
          progressMinIntervalMs,
          recognizeSpec,
          readingDirection,
          textOutBufferId,
        )
          ?: run {
            promise.reject(OcrErrorCodes.RECOGNIZE_FAILED, "nativeRecognize returned null")
            return
          }

      val ok = raw["ok"] as? Boolean ?: false
      val cancelled = raw["cancelled"] as? Boolean ?: false
      if (cancelled) {
        promise.reject(OcrErrorCodes.CANCELLED, raw["errorMessage"] as? String ?: "cancelled")
        return
      }
      if (!ok) {
        val code = (raw["errorCode"] as? String)?.ifBlank { null } ?: OcrErrorCodes.RECOGNIZE_FAILED
        val msg = raw["errorMessage"] as? String ?: "recognize failed"
        ProviderErrors.reject(promise, code, msg)
        return
      }

      val text = raw["text"] as? String ?: ""
      val spanCount = (raw["spanCount"] as? Number)?.toInt() ?: 0

      val family = raw["family"] as? String
      if (family.isNullOrBlank()) {
        promise.reject(OcrErrorCodes.INTERNAL_ERROR, "recognize result missing family")
        return
      }
      val rawText = raw["raw"] as? String
      val stopReason = raw["stopReason"] as? String
      val complete = raw["complete"] as? Boolean
      val isVlm =
        family == "doc_vlm" || family == "nemotron_parse" || family == "paddleocr_vl"
      if (isVlm && (rawText == null || stopReason.isNullOrBlank() || complete == null)) {
        Log.e(
          TAG,
          "recognize extras missing family=$family raw=${rawText != null} " +
            "stopReason=${stopReason ?: "null"} complete=$complete",
        )
        promise.reject(OcrErrorCodes.INTERNAL_ERROR, "recognize result missing extras")
        return
      }

      // Native recognize already filled the text buffer (text, spans, OCR layout).
      Log.i(
        TAG,
        "recognize ok image=$imageBufferId spans=$spanCount textLen=${text.length} rawLen=${(rawText ?: "").length}",
      )
      val result = Arguments.createMap()
      result.putString("family", family)
      result.putInt("spanCount", spanCount)
      result.putString("raw", rawText ?: "")
      val instructionSpec = raw["instructionSpec"] as? String
      if (!instructionSpec.isNullOrEmpty()) {
        result.putString("instructionSpec", instructionSpec)
      }
      @Suppress("UNCHECKED_CAST")
      val content = raw["content"] as? HashMap<String, Any>
      if (content != null) {
        val contentMap = Arguments.createMap()
        (content["format"] as? String)?.let { contentMap.putString("format", it) }
        (content["value"] as? String)?.let { contentMap.putString("value", it) }
        (content["language"] as? String)?.let { contentMap.putString("language", it) }
        result.putMap("content", contentMap)
      }
      @Suppress("UNCHECKED_CAST")
      val elementMaps = raw["elements"] as? ArrayList<HashMap<String, Any>>
      if (elementMaps != null) {
        val elementsArr = Arguments.createArray()
        for (element in elementMaps) {
          elementsArr.pushMap(nativeElementToMap(element))
        }
        result.putArray("elements", elementsArr)
      }
      if (isVlm && stopReason != null && complete != null) {
        result.putString("stopReason", stopReason)
        result.putBoolean("complete", complete)
      }
      promise.resolve(result)
    } catch (e: Exception) {
      Log.e(TAG, "ocrRecognize failed", e)
      promise.reject(OcrErrorCodes.RECOGNIZE_FAILED, e.message, e)
    } finally {
      if (operationId.isNotEmpty()) OcrNative.unregisterProgressListener(operationId)
    }
  }

  private fun readFrameIndices(options: ReadableMap?): IntArray? {
    if (options == null || !options.hasKey("frames") || options.isNull("frames")) return null
    val arr: ReadableArray = options.getArray("frames") ?: return null
    if (arr.size() == 0) return null
    val out = IntArray(arr.size())
    for (i in 0 until arr.size()) {
      out[i] = arr.getDouble(i).toInt()
    }
    return out
  }

  private fun nativeElementToMap(raw: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    (raw["kind"] as? String)?.let { map.putString("kind", it) }
    map.putInt("frameIndex", (raw["frameIndex"] as? Number)?.toInt() ?: 0)
    @Suppress("UNCHECKED_CAST")
    val quadList = raw["quad"] as? ArrayList<Any>
    if (quadList != null) {
      val quad = Arguments.createArray()
      for (i in 0 until 8) {
        quad.pushDouble((quadList.getOrNull(i) as? Number)?.toDouble() ?: 0.0)
      }
      map.putArray("quad", quad)
    }
    (raw["utf16Start"] as? Number)?.toInt()?.let { map.putInt("utf16Start", it) }
    (raw["utf16End"] as? Number)?.toInt()?.let { map.putInt("utf16End", it) }
    (raw["headingLevel"] as? Number)?.toInt()?.let { map.putInt("headingLevel", it) }
    (raw["checked"] as? Boolean)?.let { map.putBoolean("checked", it) }
    return map
  }

  private fun detectMapToWritable(raw: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", raw["success"] as? Boolean ?: false)
    val modelType = raw["modelType"] as? String
    if (!modelType.isNullOrBlank()) map.putString("modelType", modelType)
    val family = raw["family"] as? String
    if (!family.isNullOrBlank()) map.putString("family", family)
    map.putBoolean("hasDet", raw["hasDet"] as? Boolean ?: false)
    map.putBoolean("hasRec", raw["hasRec"] as? Boolean ?: false)
    map.putBoolean("hasCls", raw["hasCls"] as? Boolean ?: false)
    map.putBoolean("hasRecYml", raw["hasRecYml"] as? Boolean ?: false)
    val quantization = raw["quantization"] as? String
    if (!quantization.isNullOrBlank()) map.putString("quantization", quantization)
    val sizeTier = raw["sizeTier"] as? String
    if (!sizeTier.isNullOrBlank()) map.putString("sizeTier", sizeTier)
    val errCode = raw["errorCode"] as? String
    if (!errCode.isNullOrBlank()) map.putString("errorCode", errCode)
    val errMsg = raw["errorMessage"] as? String ?: raw["error"] as? String
    if (!errMsg.isNullOrBlank()) {
      map.putString("errorMessage", errMsg)
      map.putString("error", errMsg)
    }

    DetectPaths.putInto(map, raw)

    val sourcesArr = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val sources = raw["detectionSources"] as? ArrayList<*>
    sources?.forEach { entry ->
      val s = entry as? String
      if (!s.isNullOrBlank()) sourcesArr.pushString(s)
    }
    if (sourcesArr.size() > 0) {
      map.putArray("detectionSources", sourcesArr)
    }

    val modelsArr = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val models = raw["detectedModels"] as? ArrayList<*>
    models?.forEach { entry ->
      @Suppress("UNCHECKED_CAST")
      val m = entry as? HashMap<String, Any> ?: return@forEach
      val row = Arguments.createMap()
      val type = m["type"] as? String
      val dir = m["modelDir"] as? String
      if (!type.isNullOrBlank()) row.putString("type", type)
      if (!dir.isNullOrBlank()) row.putString("modelDir", dir)
      modelsArr.pushMap(row)
    }
    map.putArray("detectedModels", modelsArr)

    SherpaOnnxModule.publicLanguageRowsToWritableArray(
      raw["languages"] as? ArrayList<*>
    )?.let { rows ->
      map.putArray("languages", rows)
    }

    return map
  }
}
