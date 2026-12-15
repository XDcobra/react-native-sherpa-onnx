package com.sherpaonnx.speakerembedding.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.speakerembedding.core.SpeakerEmbeddingErrorCodes
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded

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

  /**
   * The speaker identification live pipeline of each extractor instance (busy policy of its start;
   * stopped by the registry's quiesce step before a re-init or a destroy of the extractor releases
   * its engine), and the manager each one labels with: a destroy of a manager stops them too.
   */
  internal val livePipelines = InstancePipelines()
  private val liveManagerOfInstance = ConcurrentHashMap<String, String>()

  /** Remembers that the live pipeline of [instanceId] labels with [managerId]. */
  internal fun trackLiveManager(instanceId: String, managerId: String) {
    liveManagerOfInstance[instanceId] = managerId
  }

  private fun stopLivePipelinesOfManager(managerId: String) {
    for ((instanceId, id) in liveManagerOfInstance.entries.toList()) {
      if (id == managerId) livePipelines.stopActive(instanceId)
    }
  }

  /** Whether an extractor of this id is in the native registry and usable. */
  fun hasExtractor(instanceId: String): Boolean = nativeHasExtractor(instanceId)

  /** Whether a manager of this id is in the native registry and usable. */
  fun hasManager(managerId: String): Boolean = nativeHasManager(managerId)

  fun shutdown() {
    computeExecutor.shutdownNow()
    livePipelines.stopAll()
    // The native registry owns the engines; an in-flight compute keeps its lease on its engine.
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

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (speaker-embedding/sherpa-onnx-speaker-embedding-init.h: envelope, rows, kind, detect or
   * validate), re-inits the id in the shared extractor registry and names the code of a failure
   * (the speaker embedding code row).
   */
  fun initializeSpeakerEmbeddingExtractor(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitializeExtractor(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { stopExtractorUses(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(INIT_FAILED, "Speaker embedding initialize returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: INIT_FAILED,
          (result["error"] as? String)?.takeIf { it.isNotBlank() }
            ?: "Failed to initialize speaker embedding extractor",
          ProviderErrors.reportOf(result),
        )
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      ProviderErrors.putExecutionProvider(out, result)
      out.putInt("dim", (result["dim"] as? Number)?.toInt() ?: 0)
      out.putString("modelType", (result["modelType"] as? String) ?: "unknown")
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to initialize speaker embedding extractor", e)
      promise.reject(
        INIT_FAILED,
        "Failed to initialize speaker embedding extractor: ${e.message}",
        e,
      )
    }
  }

  fun computeSpeakerEmbeddingOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    operationId: String?,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the one shared preflight
    // (kind, existence, not empty), the same on both platforms.
    try {
      nativeCheckExtractor(instanceId)
      OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, audioBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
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
          if ((e as? NativeCodedException)?.code == CANCELLED) {
            promise.reject(CANCELLED, "Speaker embedding cancelled", e)
          } else {
            Log.e(TAG, "Speaker embedding compute failed", e)
            // A coded native failure (the shared offline view's buffer codes, the module's
            // `SPEAKER_EMBEDDING_*` and provider codes) keeps its code.
            rejectRunFailure(promise, e, "Speaker embedding compute failed")
          }
        }
      }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
      promise.reject(COMPUTE_FAILED, "Speaker embedding module is shutting down", e)
    }
  }

  fun cancelSpeakerEmbedding(operationId: String, promise: Promise) {
    try {
      com.sherpaonnx.cancel.NativeCancel.cancel(operationId)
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
    // The instance and the manager first (blank id, no usable engine: coded), then the one shared
    // preflight (kind, existence, not empty), the same on both platforms.
    try {
      nativeCheckExtractor(instanceId)
      nativeCheckManager(managerId)
      OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, audioBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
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
        rejectRunFailure(promise, e, "Speaker identify offline failed")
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
    // The instance and the manager first (blank id, no usable engine: coded), then the one shared
    // preflight (kind, existence, not empty), the same on both platforms.
    try {
      nativeCheckExtractor(instanceId)
      nativeCheckManager(managerId)
      OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, audioBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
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
      rejectRunFailure(promise, e, "Speaker verify offline failed")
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
    // The instance and the manager first (blank id, no usable engine: coded).
    try {
      nativeCheckExtractor(instanceId)
      nativeCheckManager(managerId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
        // One shared preflight (kind, existence, not empty), the same on both platforms.
        try {
          OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, audioBufferId)
        } catch (e: NativeCodedException) {
          rejectCoded(promise, e)
          return
        }
        val audioInEntry = PipelineAudioRegistry.getOffline(audioBufferId)
        if (audioInEntry == null) {
          // Released between the preflight and here.
          promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioBufferId")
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
      rejectRunFailure(promise, e, "Speaker enroll offline failed")
    }
  }

  /**
   * The quiesce step of a re-init / destroy of an extractor: its live pipeline stops, and its
   * cancellable computes end as SPEAKER_EMBEDDING_CANCELLED (template v2.5).
   */
  private fun stopExtractorUses(instanceId: String) {
    livePipelines.stopActive(instanceId)
    nativeStopRuns(instanceId)
  }

  fun destroySpeakerEmbeddingExtractor(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnloadExtractor(instanceId, Runnable { stopExtractorUses(instanceId) })
      liveManagerOfInstance.remove(instanceId)
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  /**
   * A converter only: the shared C++ checks the id and the dimension (`dim`, a whole number of at
   * least 1), re-inits the manager id in the shared manager registry and names the code of a
   * failure (the speaker embedding manager code row).
   */
  fun createSpeakerEmbeddingManager(
    managerId: String,
    dim: Double,
    promise: Promise,
  ) {
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeCreateManager(
        managerId,
        hashMapOf<String, Any>("dim" to dim),
        Runnable { stopLivePipelinesOfManager(managerId) },
      ) as? HashMap<String, Any>
      if (result == null || result["success"] as? Boolean != true) {
        ProviderErrors.rejectInitFailure(
          promise,
          result?.get("code") as? String ?: MANAGER_FAILED,
          (result?.get("error") as? String)?.takeIf { it.isNotBlank() }
            ?: "Failed to create speaker embedding manager",
          ProviderErrors.reportOf(result),
        )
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "contains failed: ${e.message}", e)
    }
  }

  fun speakerEmbeddingManagerNumSpeakers(managerId: String, promise: Promise) {
    try {
      promise.resolve(nativeManagerNumSpeakers(managerId))
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(MANAGER_FAILED, "getEmbedding failed: ${e.message}", e)
    }
  }

  fun destroySpeakerEmbeddingManager(managerId: String, promise: Promise) {
    try {
      // Deferred-free like an extractor: native drops the id at once, runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeDestroyManager(managerId, Runnable { stopLivePipelinesOfManager(managerId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(DESTROY_FAILED, "Failed to release resources", e)
    }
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
    // The instance and the manager first (blank id, no usable engine: coded).
    try {
      nativeCheckExtractor(instanceId)
      nativeCheckManager(managerId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }

    // One shared preflight (kind, existence, not empty), the same on both platforms.
    try {
      OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, audioInId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioInId")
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
    // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise).
    try {
      OfflineRun.preflight(OfflineRun.SPEAKER_EMBEDDING, "", segmentOutBufferId = segmentsOutId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
        rejectRunFailure(promise, e, "Speaker identification labeling failed")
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

  /**
   * Rejects a failed offline run: a coded native failure ([NativeCodedException]: the shared
   * offline view's codes, `SPEAKER_EMBEDDING_*`, a provider failure with its provider in
   * userInfo) keeps its code, anything else is `SPEAKER_EMBEDDING_COMPUTE_FAILED`.
   */
  private fun rejectRunFailure(promise: Promise, e: Exception, fallbackMessage: String) {
    if (e is NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val detail = e.message?.takeIf { it.isNotBlank() } ?: fallbackMessage
    ProviderErrors.reject(promise, (e as? NativeCodedException)?.code ?: COMPUTE_FAILED, detail, e)
  }

  /**
   * One native lease on the extractor for the whole call (the buffer read and the compute). Throws
   * a coded SPEAKER_EMBEDDING_INVALID_ARGUMENT / SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND when the id
   * has no usable engine, and the coded failure of the compute (cancelled, provider, ...).
   */
  fun computeEmbeddingFromBuffer(
    instanceId: String,
    bufferId: String,
    startSample: Int,
    endSampleExclusive: Int,
    operationId: String? = null,
  ): FloatArray {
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
      throw NativeCodedException(code, error)
    }
    return result["embedding"] as? FloatArray
      ?: throw IllegalStateException("Speaker embedding compute missing embedding")
  }

  /**
   * Synchronous compute for offline-live workers (worker thread; not Promise/TM). One native lease
   * per call: a destroy of the extractor stops the pipeline first (the registry's quiesce step).
   */
  fun computeEmbeddingFromSamples(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): FloatArray {
    val result = nativeComputeEmbedding(instanceId, samples, sampleRate)
      ?: throw IllegalStateException("Speaker embedding compute returned null")
    if (result["success"] as? Boolean != true) {
      val code =
        (result["errorCode"] as? String)?.takeIf { it.isNotBlank() } ?: COMPUTE_FAILED
      val error =
        (result["error"] as? String)?.takeIf { it.isNotBlank() }
          ?: "Speaker embedding compute failed"
      throw NativeCodedException(code, error)
    }
    return result["embedding"] as? FloatArray
      ?: throw IllegalStateException("Speaker embedding compute missing embedding")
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

    DetectPaths.putInto(map, result)

    return map
  }

  companion object {
    private const val TAG = "SherpaOnnxSpeakerEmbedding"
    private const val DETECT_FAILED = SpeakerEmbeddingErrorCodes.DETECT_FAILED
    private const val INIT_FAILED = SpeakerEmbeddingErrorCodes.INIT_FAILED
    private const val COMPUTE_FAILED = SpeakerEmbeddingErrorCodes.COMPUTE_FAILED
    private const val MANAGER_FAILED = SpeakerEmbeddingErrorCodes.MANAGER_FAILED
    private const val BUFFER_NOT_FOUND = SpeakerEmbeddingErrorCodes.BUFFER_NOT_FOUND
    private const val INVALID_ARGUMENT = SpeakerEmbeddingErrorCodes.INVALID_ARGUMENT
    private const val CANCELLED = SpeakerEmbeddingErrorCodes.CANCELLED
    private const val OFFLINE_OOM = SpeakerEmbeddingErrorCodes.OUT_OF_MEMORY
    private const val DESTROY_FAILED = SpeakerEmbeddingErrorCodes.DESTROY_FAILED

    /**
     * The whole extractor init in one native call: `options` is the caller's option map as typed
     * values (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map. The native side resolves everything first (a failure leaves
     * the old engine untouched), then re-inits the id in the shared registry and runs `quiesce`
     * (stop the live pipeline of the id) before it waits for the uses of the old engine to end.
     * Returns success with the model facts, or `code` (the speaker embedding code row of the shared
     * C++) and `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitializeExtractor(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    // Every call below holds a native lease on the engine for its duration and throws a coded
    // SPEAKER_EMBEDDING_INVALID_ARGUMENT / SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND when the id has no
    // usable engine.
    @JvmStatic
    private external fun nativeCheckExtractor(instanceId: String)

    @JvmStatic
    private external fun nativeCheckManager(managerId: String)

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
    private external fun nativeHasExtractor(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeHasManager(managerId: String): Boolean

    /** Stops the cancellable computes of the extractor (they end as SPEAKER_EMBEDDING_CANCELLED). */
    @JvmStatic
    private external fun nativeStopRuns(instanceId: String)

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnloadExtractor(instanceId: String, quiesce: Runnable)

    /** The whole manager create: `options` carries `dim`; the same registry steps as an extractor init. */
    @JvmStatic
    private external fun nativeCreateManager(
      managerId: String,
      options: HashMap<String, Any>,
      quiesce: Runnable,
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
    private external fun nativeDestroyManager(managerId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
