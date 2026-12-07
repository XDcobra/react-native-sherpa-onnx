package com.sherpaonnx.speakerembedding.facade

import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.speakerembedding.config.SpeakerEmbeddingInitOptionsParser
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors

internal class SherpaOnnxSpeakerEmbeddingHelper(
  private val nativeDetectSpeakerEmbeddingModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?,
) {

  // Standalone embedding calls run here so the module thread stays free to
  // deliver a cancel while one is computing.
  private val computeExecutor = Executors.newCachedThreadPool()
  private val activeExtractorIds = ConcurrentHashMap.newKeySet<String>()

  private fun extractorGateKey(instanceId: String): String = "speaker-emb:$instanceId"

  fun shutdown() {
    computeExecutor.shutdownNow()
    val ids = activeExtractorIds.toList()
    activeExtractorIds.clear()
    for (id in ids) {
      NativeInstanceGate.releaseWhenIdle(extractorGateKey(id)) {
        try {
          nativeUnloadExtractor(id)
        } catch (_: Exception) {
        }
      }
    }
    nativeShutdownAll()
  }

  fun detectSpeakerEmbeddingModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    try {
      val result =
        nativeDetectSpeakerEmbeddingModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        promise.reject(DETECT_FAILED, "Speaker embedding model detection returned null")
        return
      }
      promise.resolve(detectResultToWritable(result))
    } catch (e: Exception) {
      Log.e(TAG, "Speaker embedding detection failed", e)
      promise.reject(
        DETECT_FAILED,
        "Speaker embedding model detection failed: ${e.message}",
        e,
      )
    }
  }

  fun initializeSpeakerEmbeddingExtractor(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "instanceId is required")
      return
    }
    val parsed = SpeakerEmbeddingInitOptionsParser.parse(options)
    if (parsed == null) {
      promise.reject(
        INIT_FAILED,
        if (options.hasKey("initMode") && options.getString("initMode") == "custom") {
          "custom init requires initMode, modelType, and modelPaths"
        } else {
          "auto init requires modelDir"
        },
      )
      return
    }
    try {
      if (parsed.initMode == "custom") {
        initializeExtractorCustom(instanceId, parsed, promise)
      } else {
        initializeExtractorAuto(instanceId, parsed, promise)
      }
    } catch (e: Exception) {
      Log.e(TAG, "Failed to initialize speaker embedding extractor", e)
      promise.reject(
        INIT_FAILED,
        "Failed to initialize speaker embedding extractor: ${e.message}",
        e,
      )
    }
  }

  private fun initializeExtractorCustom(
    instanceId: String,
    parsed: SpeakerEmbeddingInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelTypeStr = parsed.modelType.trim()
    if (modelTypeStr.isEmpty() || modelTypeStr == "auto") {
      promise.reject(INIT_FAILED, "custom init requires a concrete modelType")
      return
    }
    if (modelTypeStr !in SUPPORTED_TYPES) {
      promise.reject(INIT_FAILED, "Unsupported speaker embedding model type: $modelTypeStr")
      return
    }
    val pathStrings = parsed.modelPaths.orEmpty()
    if (pathStrings["model"].isNullOrBlank()) {
      promise.reject(INIT_FAILED, "custom init requires modelPaths.model")
      return
    }
    val result = nativeInitializeExtractorCustom(
      instanceId,
      modelTypeStr,
      HashMap(pathStrings),
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveInitResult(instanceId, result, promise)
  }

  private fun initializeExtractorAuto(
    instanceId: String,
    parsed: SpeakerEmbeddingInitOptionsParser.Parsed,
    promise: Promise,
  ) {
    val modelDir = parsed.modelDir.orEmpty()
    if (modelDir.isBlank()) {
      promise.reject(INIT_FAILED, "modelDir is required for initMode auto")
      return
    }
    val result = nativeInitializeExtractorAuto(
      instanceId,
      modelDir,
      parsed.modelType,
      parsed.numThreads.toInt().coerceAtLeast(1),
      parsed.provider,
      parsed.debug,
    )
    resolveInitResult(instanceId, result, promise)
  }

  private fun resolveInitResult(
    instanceId: String,
    result: HashMap<String, Any>?,
    promise: Promise,
  ) {
    if (result == null) {
      promise.reject(INIT_FAILED, "Speaker embedding initialize returned null")
      return
    }
    val success = result["success"] as? Boolean == true
    if (!success) {
      val code = (result["errorCode"] as? String)?.takeIf { it.isNotBlank() } ?: INIT_FAILED
      val error = (result["error"] as? String)?.takeIf { it.isNotBlank() }
        ?: "Failed to initialize speaker embedding extractor"
      if (code == INIT_FAILED) {
        ProviderErrors.rejectInit(promise, result, INIT_FAILED, error)
      } else {
        promise.reject(code, error)
      }
      return
    }
    activeExtractorIds.add(instanceId)
    val out = Arguments.createMap()
    out.putBoolean("success", true)
    ProviderErrors.putExecutionProvider(out, result)
    out.putInt("dim", (result["dim"] as? Number)?.toInt() ?: 0)
    out.putString("modelType", (result["modelType"] as? String) ?: "unknown")
    promise.resolve(out)
  }

  fun computeSpeakerEmbeddingOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    operationId: String?,
    promise: Promise,
  ) {
    if (!audioBufferId.startsWith("off_")) {
      promise.reject(
        BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) , got: $audioBufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(BUFFER_EMPTY, "Input offline audio buffer is empty: $audioBufferId")
      return
    }

    val hasStart = startSample != null
    val hasEnd = endSample != null
    if (hasStart != hasEnd) {
      promise.reject(
        INVALID_ARGUMENT,
        "startSample and endSample must both be provided or both omitted",
      )
      return
    }

    val (start, end) = offlineSampleRange(startSample, endSample, audioInEntry.numSamples)
    if (start >= 0 && end <= start) {
      val out = Arguments.createMap()
      out.putArray("embedding", Arguments.createArray())
      promise.resolve(out)
      return
    }

    // A cancel that reaches native code before the compute starts is kept by
    // the native registry and applied when the compute registers its id.
    try {
      computeExecutor.execute {
        try {
          val embedding = computeEmbeddingFromBuffer(
            instanceId,
            audioBufferId,
            start,
            end,
            operationId,
          )
          val arr = Arguments.createArray()
          for (v in embedding) {
            arr.pushDouble(v.toDouble())
          }
          val out = Arguments.createMap()
          out.putArray("embedding", arr)
          promise.resolve(out)
        } catch (e: Exception) {
          if (e.message?.startsWith(CANCELLED) == true) {
            promise.reject(CANCELLED, "Speaker embedding cancelled", e)
          } else {
            Log.e(TAG, "Speaker embedding compute failed", e)
            if (!ProviderErrors.rejectIfProviderFailure(promise, e)) {
              // The native result carries a module code (`SPEAKER_EMBEDDING_OUT_OF_MEMORY`, ...) as `CODE: detail`.
              val message = e.message.orEmpty()
              val code =
                if (message.startsWith("SPEAKER_EMBEDDING_")) {
                  message.substringBefore(':').trim().ifBlank { COMPUTE_FAILED }
                } else {
                  COMPUTE_FAILED
                }
              val detail =
                when {
                  message.startsWith("SPEAKER_EMBEDDING_") && message.contains(':') ->
                    message.substringAfter(':').trim()
                  message.isNotBlank() -> message
                  else -> "Speaker embedding compute failed"
                }
              promise.reject(code, detail, e)
            }
          }
        }
      }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
      promise.reject(COMPUTE_FAILED, "Speaker embedding module is shutting down", e)
    }
  }

  fun cancelSpeakerEmbedding(operationId: String, promise: Promise) {
    try {
      nativeCancelCompute(operationId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject(COMPUTE_FAILED, e.message, e)
    }
  }

  fun identifySpeakerOffline(
    instanceId: String,
    managerId: String,
    audioBufferId: String,
    threshold: Double,
    startSample: Double?,
    endSample: Double?,
    operationId: String?,
    promise: Promise,
  ) {
    if (!audioBufferId.startsWith("off_")) {
      promise.reject(
        BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) , got: $audioBufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(BUFFER_EMPTY, "Input offline audio buffer is empty: $audioBufferId")
      return
    }

    val hasStart = startSample != null
    val hasEnd = endSample != null
    if (hasStart != hasEnd) {
      promise.reject(
        INVALID_ARGUMENT,
        "startSample and endSample must both be provided or both omitted",
      )
      return
    }

    // Off the module thread so a cancel can be delivered while it computes.
    try {
      computeExecutor.execute {
      try {
        val (start, end) = offlineSampleRange(startSample, endSample, audioInEntry.numSamples)
        if (start >= 0 && end <= start) {
          val out = Arguments.createMap()
          out.putString("name", "")
          promise.resolve(out)
          return@execute
        }

        val embedding =
          computeEmbeddingFromBuffer(
            instanceId,
            audioBufferId,
            start,
            end,
            operationId,
          )
        val name = searchSpeaker(managerId, embedding, threshold.toFloat())
        val out = Arguments.createMap()
        out.putString("name", name)
        promise.resolve(out)
      } catch (e: Exception) {
        Log.e(TAG, "Speaker identify offline failed", e)
        val message = e.message.orEmpty()
        val code =
          when {
            message.startsWith("SPEAKER_EMBEDDING_") ->
              message.substringBefore(':').trim().ifBlank { COMPUTE_FAILED }
            else -> COMPUTE_FAILED
          }
        val detail =
          when {
            message.contains(':') -> message.substringAfter(':').trim()
            message.isNotBlank() -> message
            else -> "Speaker identify offline failed"
          }
        ProviderErrors.reject(promise, code, detail, e)
      }
      }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
      promise.reject(COMPUTE_FAILED, "Speaker embedding module is shutting down", e)
    }
  }

  fun verifySpeakerOffline(
    instanceId: String,
    managerId: String,
    audioBufferId: String,
    name: String,
    threshold: Double,
    startSample: Double?,
    endSample: Double?,
    promise: Promise,
  ) {
    if (!audioBufferId.startsWith("off_")) {
      promise.reject(
        BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*) , got: $audioBufferId",
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(BUFFER_EMPTY, "Input offline audio buffer is empty: $audioBufferId")
      return
    }

    val hasStart = startSample != null
    val hasEnd = endSample != null
    if (hasStart != hasEnd) {
      promise.reject(
        INVALID_ARGUMENT,
        "startSample and endSample must both be provided or both omitted",
      )
      return
    }

    try {
      val (start, end) = offlineSampleRange(startSample, endSample, audioInEntry.numSamples)
      if (start >= 0 && end <= start) {
        promise.resolve(okMap(false))
        return
      }

      val embedding =
        computeEmbeddingFromBuffer(
          instanceId,
          audioBufferId,
          start,
          end,
        )
      val ok = verifySpeaker(managerId, name, embedding, threshold.toFloat())
      promise.resolve(okMap(ok))
    } catch (e: Exception) {
      Log.e(TAG, "Speaker verify offline failed", e)
      val message = e.message.orEmpty()
      val code =
        when {
          message.startsWith("SPEAKER_EMBEDDING_") ->
            message.substringBefore(':').trim().ifBlank { COMPUTE_FAILED }
          else -> COMPUTE_FAILED
        }
      val detail =
        when {
          message.contains(':') -> message.substringAfter(':').trim()
          message.isNotBlank() -> message
          else -> "Speaker verify offline failed"
        }
      ProviderErrors.reject(promise, code, detail, e)
    }
  }

  fun enrollSpeakerOffline(
    instanceId: String,
    managerId: String,
    name: String,
    audioBufferIds: ReadableArray,
    startSamples: ReadableArray?,
    endSamples: ReadableArray?,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "instanceId is required")
      return
    }
    if (managerId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "managerId is required")
      return
    }
    if (name.isBlank()) {
      promise.reject(MANAGER_FAILED, "name is required")
      return
    }
    val countIds = audioBufferIds.size()
    if (countIds <= 0) {
      promise.reject(INVALID_ARGUMENT, "audioBufferIds must contain at least one buffer id")
      return
    }

    val hasStarts = startSamples != null
    val hasEnds = endSamples != null
    if (hasStarts != hasEnds) {
      promise.reject(
        INVALID_ARGUMENT,
        "startSamples and endSamples must both be provided or both omitted",
      )
      return
    }
    if (hasStarts) {
      if (startSamples!!.size() != countIds || endSamples!!.size() != countIds) {
        promise.reject(
          INVALID_ARGUMENT,
          "startSamples and endSamples must match audioBufferIds length",
        )
        return
      }
    }

    try {
      val embeddings = ArrayList<FloatArray>()
      for (i in 0 until countIds) {
        val audioBufferId = audioBufferIds.getString(i)
        if (audioBufferId.isNullOrBlank()) {
          promise.reject(INVALID_ARGUMENT, "audioBufferIds[$i] is required")
          return
        }
        if (!audioBufferId.startsWith("off_")) {
          promise.reject(
            BUFFER_KIND_MISMATCH,
            "Expected offline audio buffer (off_*) , got: $audioBufferId",
          )
          return
        }
        val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
        if (audioInEntry == null) {
          promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
          return
        }
        if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
          promise.reject(BUFFER_EMPTY, "Input offline audio buffer is empty: $audioBufferId")
          return
        }

        val start: Int
        val end: Int
        if (!hasStarts || startSamples!!.isNull(i)) {
          val endIsNull = !hasStarts || endSamples!!.isNull(i)
          if (hasStarts && startSamples!!.isNull(i) != endIsNull) {
            promise.reject(
              INVALID_ARGUMENT,
              "startSamples[$i] and endSamples[$i] must both be provided or both null",
            )
            return
          }
          start = -1
          end = -1
        } else {
          if (endSamples!!.isNull(i)) {
            promise.reject(
              INVALID_ARGUMENT,
              "startSamples[$i] and endSamples[$i] must both be provided or both null",
            )
            return
          }
          val rangeStart =
            kotlin.math.floor(startSamples.getDouble(i)).toInt().coerceAtLeast(0)
          val endRaw =
            kotlin.math.floor(endSamples.getDouble(i)).toInt().coerceAtLeast(rangeStart)
          val rangeEnd = endRaw.coerceAtMost(audioInEntry.numSamples)
          if (rangeEnd <= rangeStart) {
            continue
          }
          start = rangeStart
          end = rangeEnd
        }
        embeddings.add(
          computeEmbeddingFromBuffer(
            instanceId,
            audioBufferId,
            start,
            end,
          ),
        )
      }

      if (embeddings.isEmpty()) {
        val out = Arguments.createMap()
        out.putBoolean("ok", false)
        out.putArray("embeddings", Arguments.createArray())
        promise.resolve(out)
        return
      }

      val dim = embeddings[0].size
      val flat = FloatArray(dim * embeddings.size)
      var offset = 0
      for (emb in embeddings) {
        if (emb.size != dim) {
          promise.reject(COMPUTE_FAILED, "Speaker embedding dimension mismatch during enroll")
          return
        }
        System.arraycopy(emb, 0, flat, offset, dim)
        offset += dim
      }

      val addResult = nativeManagerAdd(managerId, name, flat, embeddings.size)
      val ok = addResult?.get("ok") as? Boolean == true
      val embArr = Arguments.createArray()
      for (v in flat) {
        embArr.pushDouble(v.toDouble())
      }
      val out = Arguments.createMap()
      out.putBoolean("ok", ok)
      out.putArray("embeddings", embArr)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(TAG, "Speaker enroll offline failed", e)
      val message = e.message.orEmpty()
      val code =
        when {
          message.startsWith("SPEAKER_EMBEDDING_") ->
            message.substringBefore(':').trim().ifBlank { COMPUTE_FAILED }
          else -> COMPUTE_FAILED
        }
      val detail =
        when {
          message.contains(':') -> message.substringAfter(':').trim()
          message.isNotBlank() -> message
          else -> "Speaker enroll offline failed"
        }
      ProviderErrors.reject(promise, code, detail, e)
    }
  }

  fun destroySpeakerEmbeddingExtractor(instanceId: String, promise: Promise) {
    activeExtractorIds.remove(instanceId)
    NativeInstanceGate.releaseWhenIdle(extractorGateKey(instanceId)) {
      nativeUnloadExtractor(instanceId)
    }
    promise.resolve(null)
  }

  fun createSpeakerEmbeddingManager(
    managerId: String,
    dim: Double,
    promise: Promise,
  ) {
    if (managerId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "managerId is required")
      return
    }
    val dimInt = dim.toInt()
    if (dimInt <= 0) {
      promise.reject(MANAGER_FAILED, "dim must be > 0")
      return
    }
    try {
      val result = nativeCreateManager(managerId, dimInt)
      if (result == null || result["success"] as? Boolean != true) {
        val error =
          (result?.get("error") as? String)?.takeIf { it.isNotBlank() }
            ?: "Failed to create speaker embedding manager"
        promise.reject(MANAGER_FAILED, error)
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to create speaker embedding manager", e)
      promise.reject(
        MANAGER_FAILED,
        "Failed to create speaker embedding manager: ${e.message}",
        e,
      )
    }
  }

  fun speakerEmbeddingManagerAdd(
    managerId: String,
    name: String,
    embeddings: ReadableArray,
    count: Double,
    promise: Promise,
  ) {
    val countInt = count.toInt()
    if (countInt <= 0) {
      promise.reject(MANAGER_FAILED, "count must be > 0")
      return
    }
    try {
      val flat = FloatArray(embeddings.size()) { i -> embeddings.getDouble(i).toFloat() }
      val result = nativeManagerAdd(managerId, name, flat, countInt)
      promise.resolve(okMap(result?.get("ok") as? Boolean == true))
    } catch (e: Exception) {
      Log.e(TAG, "speakerEmbeddingManagerAdd failed", e)
      promise.reject(MANAGER_FAILED, "add failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerRemove(
    managerId: String,
    name: String,
    promise: Promise,
  ) {
    try {
      val result = nativeManagerRemove(managerId, name)
      promise.resolve(okMap(result?.get("ok") as? Boolean == true))
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "remove failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerSearch(
    managerId: String,
    embedding: ReadableArray,
    threshold: Double,
    promise: Promise,
  ) {
    try {
      val emb = FloatArray(embedding.size()) { i -> embedding.getDouble(i).toFloat() }
      val result = nativeManagerSearch(managerId, emb, threshold.toFloat())
      val out = Arguments.createMap()
      out.putString("name", (result?.get("name") as? String).orEmpty())
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "search failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerVerify(
    managerId: String,
    name: String,
    embedding: ReadableArray,
    threshold: Double,
    promise: Promise,
  ) {
    try {
      val emb = FloatArray(embedding.size()) { i -> embedding.getDouble(i).toFloat() }
      val result = nativeManagerVerify(managerId, name, emb, threshold.toFloat())
      promise.resolve(okMap(result?.get("ok") as? Boolean == true))
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "verify failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerContains(
    managerId: String,
    name: String,
    promise: Promise,
  ) {
    try {
      val result = nativeManagerContains(managerId, name)
      promise.resolve(okMap(result?.get("ok") as? Boolean == true))
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "contains failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerNumSpeakers(managerId: String, promise: Promise) {
    try {
      promise.resolve(nativeManagerNumSpeakers(managerId))
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "numSpeakers failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerAllSpeakerNames(managerId: String, promise: Promise) {
    try {
      val result = nativeManagerAllSpeakerNames(managerId)
      @Suppress("UNCHECKED_CAST")
      val namesList = result?.get("names") as? ArrayList<String> ?: arrayListOf()
      val names = Arguments.createArray()
      for (n in namesList) {
        names.pushString(n)
      }
      val out = Arguments.createMap()
      out.putArray("names", names)
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "allSpeakerNames failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerGetEmbedding(
    managerId: String,
    name: String,
    promise: Promise,
  ) {
    if (name.isEmpty()) {
      promise.reject(MANAGER_FAILED, "name is empty")
      return
    }
    try {
      val result = nativeManagerGetEmbedding(managerId, name)
      val embedding = result?.get("embedding") as? FloatArray
      val out = Arguments.createMap()
      if (embedding == null) {
        out.putNull("embedding")
      } else {
        val arr = Arguments.createArray()
        for (v in embedding) {
          arr.pushDouble(v.toDouble())
        }
        out.putArray("embedding", arr)
      }
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "getEmbedding failed: ${e.message}", e)
    }
  }

  fun destroySpeakerEmbeddingManager(managerId: String, promise: Promise) {
    nativeDestroyManager(managerId)
    promise.resolve(null)
  }

  fun labelSpeakerIdentificationOfflineSegments(
    instanceId: String,
    managerId: String,
    audioInId: String,
    segmentsInId: String,
    segmentsOutId: String,
    threshold: Double,
    promise: Promise,
  ) {
    if (instanceId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "instanceId is required")
      return
    }
    if (managerId.isBlank()) {
      promise.reject(INVALID_ARGUMENT, "managerId is required")
      return
    }

    if (!audioInId.startsWith("off_")) {
      promise.reject(
        BUFFER_KIND_MISMATCH,
        "Expected offline audio buffer (off_*), got: $audioInId"
      )
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInId)
    if (audioInEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioInId")
      return
    }
    if (audioInEntry.numSamples <= 0 || audioInEntry.sampleRate <= 0) {
      promise.reject(BUFFER_EMPTY, "Input offline audio buffer is empty: $audioInId")
      return
    }

    if (!segmentsInId.startsWith("seg_off_")) {
      promise.reject(
        INVALID_ARGUMENT,
        "Expected offline segment buffer (seg_off_*) for segmentsIn, got: $segmentsInId"
      )
      return
    }
    val segmentsInEntry = SegmentPipelineRegistry.getOffline(segmentsInId)
    if (segmentsInEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline segment buffer not found: $segmentsInId")
      return
    }

    if (!segmentsOutId.startsWith("seg_off_")) {
      promise.reject(
        INVALID_ARGUMENT,
        "Expected offline segment buffer (seg_off_*) for segmentsOut, got: $segmentsOutId"
      )
      return
    }
    val segmentsOutEntry = SegmentPipelineRegistry.getOffline(segmentsOutId)
    if (segmentsOutEntry == null) {
      promise.reject(BUFFER_NOT_FOUND, "Offline segment buffer not found: $segmentsOutId")
      return
    }
    if (segmentsOutEntry.snapshotSegments().isNotEmpty()) {
      promise.reject(
        INVALID_ARGUMENT,
        "segmentsOut must be an empty offline segment buffer: $segmentsOutId"
      )
      return
    }

    computeExecutor.execute {
      try {
        val sampleRate = audioInEntry.sampleRate
        val allSegments = segmentsInEntry.snapshotSegments()
        val speechSpans = allSegments.filter { it.kind == "speech" && it.endSample > it.startSample }

        if (speechSpans.isEmpty()) {
          segmentsOutEntry.populate(emptyList())
          val emptyResult = Arguments.createMap()
          emptyResult.putInt("labeledCount", 0)
          emptyResult.putInt("unknownCount", 0)
          promise.resolve(emptyResult)
          return@execute
        }

        val records = ArrayList<SegmentRecord>(speechSpans.size)
        var labeledCount = 0
        var unknownCount = 0

        for (span in speechSpans) {
          val start = span.startSample.coerceAtLeast(0)
          val end = span.endSample.coerceAtMost(audioInEntry.numSamples)

          val speakerName: String?
          if (end > start) {
            val embedding = computeEmbeddingFromBuffer(instanceId, audioInId, start, end)
            val name = searchSpeaker(managerId, embedding, threshold.toFloat()).trim()
            if (name.isNotEmpty()) {
              speakerName = name
              labeledCount++
            } else {
              speakerName = null
              unknownCount++
            }
          } else {
            speakerName = null
            unknownCount++
          }

          val durationUs = if (span.durationUs > 0L) span.durationUs else {
            SegmentRecord.framesToUs((span.endSample - span.startSample).toLong(), sampleRate)
          }

          val payloadJson = if (speakerName != null) {
            val escaped = speakerName.replace("\"", "\\\"")
            """{"source":"sid","speakerName":"$escaped"}"""
          } else {
            """{"source":"sid"}"""
          }

          records.add(
            SegmentRecord(
              id = span.id,
              kind = "speech",
              sourceAudioBufferId = audioInId,
              startSample = span.startSample,
              endSample = span.endSample,
              sampleRate = span.sampleRate,
              durationUs = durationUs,
              confidence = span.confidence,
              payloadJson = payloadJson
            )
          )
        }

        segmentsOutEntry.populate(records)
        val result = Arguments.createMap()
        result.putInt("labeledCount", labeledCount)
        result.putInt("unknownCount", unknownCount)
        promise.resolve(result)
      } catch (e: OutOfMemoryError) {
        Log.e(TAG, "OOM during speaker identification labeling", e)
        promise.reject(
          OFFLINE_OOM,
          OfflineOomError.message("speaker-identification"),
          e
        )
      } catch (e: Exception) {
        Log.e(TAG, "Speaker identification labeling failed", e)
        val message = e.message.orEmpty()
        val code = when {
          message.startsWith("SPEAKER_EMBEDDING_") ->
            message.substringBefore(':').trim().ifBlank { COMPUTE_FAILED }
          else -> COMPUTE_FAILED
        }
        val detail = when {
          message.contains(':') -> message.substringAfter(':').trim()
          message.isNotBlank() -> message
          else -> "Speaker identification labeling failed"
        }
        ProviderErrors.reject(promise, code, detail, e)
      }
    }
  }

  /** Full buffer is -1,-1. A non-negative range with end <= start is empty. */
  private fun offlineSampleRange(
    startSample: Double?,
    endSample: Double?,
    numSamples: Int,
  ): Pair<Int, Int> {
    if (startSample == null || endSample == null) return -1 to -1
    val start = kotlin.math.floor(startSample).toInt().coerceAtLeast(0)
    val endRaw = kotlin.math.floor(endSample).toInt().coerceAtLeast(start)
    val end = endRaw.coerceAtMost(numSamples)
    return start to end
  }

  fun computeEmbeddingFromBuffer(
    instanceId: String,
    bufferId: String,
    startSample: Int,
    endSampleExclusive: Int,
    operationId: String? = null,
  ): FloatArray {
    val gateKey = extractorGateKey(instanceId)
    if (!NativeInstanceGate.beginUse(gateKey)) {
      throw IllegalStateException("$COMPUTE_FAILED: Speaker embedding extractor released: $instanceId")
    }
    try {
      val result = nativeComputeEmbeddingFromBuffer(
        instanceId,
        bufferId,
        startSample,
        endSampleExclusive,
        operationId,
      ) ?: throw IllegalStateException("Speaker embedding compute returned null")
      if (result["success"] as? Boolean != true) {
        val code =
          (result["errorCode"] as? String)?.takeIf { it.isNotBlank() } ?: COMPUTE_FAILED
        val error =
          (result["error"] as? String)?.takeIf { it.isNotBlank() }
            ?: "Speaker embedding compute failed"
        throw IllegalStateException("$code: $error")
      }
      return result["embedding"] as? FloatArray
        ?: throw IllegalStateException("Speaker embedding compute missing embedding")
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
  }

  /**
   * Synchronous compute for offline-live workers (worker thread; not Promise/TM).
   */
  fun computeEmbeddingFromSamples(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): FloatArray {
    val gateKey = extractorGateKey(instanceId)
    if (!NativeInstanceGate.beginUse(gateKey)) {
      throw IllegalStateException("$COMPUTE_FAILED: Speaker embedding extractor released: $instanceId")
    }
    try {
      val result = nativeComputeEmbedding(instanceId, samples, sampleRate)
        ?: throw IllegalStateException("Speaker embedding compute returned null")
      if (result["success"] as? Boolean != true) {
        val code =
          (result["errorCode"] as? String)?.takeIf { it.isNotBlank() } ?: COMPUTE_FAILED
        val error =
          (result["error"] as? String)?.takeIf { it.isNotBlank() }
            ?: "Speaker embedding compute failed"
        throw IllegalStateException("$code: $error")
      }
      val embedding = result["embedding"] as? FloatArray
        ?: throw IllegalStateException("Speaker embedding compute missing embedding")
      return embedding
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
  }

  /**
   * Synchronous search for offline-live workers (worker thread; not Promise/TM).
   * Returns empty string when no match.
   */
  fun searchSpeaker(
    managerId: String,
    embedding: FloatArray,
    threshold: Float,
  ): String {
    val result = nativeManagerSearch(managerId, embedding, threshold)
    return (result?.get("name") as? String).orEmpty()
  }

  /**
   * Synchronous verify for combined offline verify (worker / Helper; not Promise/TM).
   */
  fun verifySpeaker(
    managerId: String,
    name: String,
    embedding: FloatArray,
    threshold: Float,
  ): Boolean {
    val result = nativeManagerVerify(managerId, name, embedding, threshold)
    return result?.get("ok") as? Boolean == true
  }

  private fun okMap(ok: Boolean): WritableMap {
    val out = Arguments.createMap()
    out.putBoolean("ok", ok)
    return out
  }

  private fun detectResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    map.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val mt = result["modelType"] as? String
    if (!mt.isNullOrBlank()) map.putString("modelType", mt)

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
      if (arr.size() > 0) map.putArray("languages", arr)
    }

    val quantization = result["quantization"] as? String
    if (!quantization.isNullOrBlank()) map.putString("quantization", quantization)

    val detectionSources = result["detectionSources"] as? ArrayList<*>
    if (!detectionSources.isNullOrEmpty()) {
      val arr = Arguments.createArray()
      for (entry in detectionSources) {
        val value = entry as? String
        if (!value.isNullOrBlank()) arr.pushString(value)
      }
      if (arr.size() > 0) map.putArray("detectionSources", arr)
    }

    @Suppress("UNCHECKED_CAST")
    val paths = result["paths"] as? HashMap<String, Any?>
    if (paths != null) {
      val writablePaths = Arguments.createMap()
      val modelPath = paths["model"] as? String
      if (!modelPath.isNullOrBlank()) writablePaths.putString("model", modelPath)
      if (writablePaths.toHashMap().isNotEmpty()) {
        map.putMap("paths", writablePaths)
      }
    }

    return map
  }

  companion object {
    private const val TAG = "SherpaOnnxSpeakerEmbedding"
    private const val DETECT_FAILED = "SPEAKER_EMBEDDING_DETECT_FAILED"
    private const val INIT_FAILED = "SPEAKER_EMBEDDING_INIT_FAILED"
    private const val COMPUTE_FAILED = "SPEAKER_EMBEDDING_COMPUTE_FAILED"
    private const val MANAGER_FAILED = "SPEAKER_EMBEDDING_MANAGER_FAILED"
    private const val BUFFER_KIND_MISMATCH = "SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH"
    private const val BUFFER_NOT_FOUND = "SPEAKER_EMBEDDING_BUFFER_NOT_FOUND"
    private const val BUFFER_EMPTY = "SPEAKER_EMBEDDING_BUFFER_EMPTY"
    private const val INVALID_ARGUMENT = "SPEAKER_EMBEDDING_INVALID_ARGUMENT"
    private const val CANCELLED = "SPEAKER_EMBEDDING_CANCELLED"
    private const val OFFLINE_OOM = "SPEAKER_EMBEDDING_OUT_OF_MEMORY"
    private val SUPPORTED_TYPES = setOf("wespeaker", "3d-speaker", "nemo")

    @JvmStatic
    private external fun nativeInitializeExtractorAuto(
      instanceId: String,
      modelDir: String,
      modelType: String,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeInitializeExtractorCustom(
      instanceId: String,
      modelType: String,
      modelPaths: HashMap<String, String>,
      numThreads: Int,
      provider: String?,
      debug: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeComputeEmbedding(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeComputeEmbeddingFromBuffer(
      instanceId: String,
      bufferId: String,
      startSample: Int,
      endSampleExclusive: Int,
      operationId: String?,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeCancelCompute(operationId: String)

    @JvmStatic
    private external fun nativeUnloadExtractor(instanceId: String)

    @JvmStatic
    private external fun nativeCreateManager(
      managerId: String,
      dim: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerAdd(
      managerId: String,
      name: String,
      embeddings: FloatArray,
      count: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerRemove(
      managerId: String,
      name: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerSearch(
      managerId: String,
      embedding: FloatArray,
      threshold: Float,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerVerify(
      managerId: String,
      name: String,
      embedding: FloatArray,
      threshold: Float,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerContains(
      managerId: String,
      name: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerNumSpeakers(managerId: String): Int

    @JvmStatic
    private external fun nativeManagerAllSpeakerNames(
      managerId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeManagerGetEmbedding(
      managerId: String,
      name: String,
    ): HashMap<String, Any?>?

    @JvmStatic
    private external fun nativeDestroyManager(managerId: String)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
